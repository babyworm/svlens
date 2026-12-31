#include "fifo_pointer_review.h"
#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/EvalContext.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/types/Type.h"

#include <limits>

namespace sv_cdccheck {
namespace {
using namespace slang::ast;

// A disabled feature can appear at the end of a runtime predicate.
std::optional<bool> fixedBranch(const Expression& expr, EvalContext& eval) {
    if (auto value = expr.eval(eval); value.isInteger() && !value.integer().hasUnknown())
        return value.isTrue();
    if (const auto* op = expr.as_if<BinaryExpression>();
        op && (op->op == BinaryOperator::LogicalAnd || op->op == BinaryOperator::LogicalOr)) {
        const bool decisive = op->op == BinaryOperator::LogicalOr;
        if (fixedBranch(op->left(), eval) == decisive || fixedBranch(op->right(), eval) == decisive)
            return decisive;
    }
    return std::nullopt;
}

struct Write {
    const Symbol* target;
    const AssignmentExpression* assignment;
    unsigned run;
};

void activeWrites(const Statement& stmt, EvalContext& eval, std::vector<Write>& writes, unsigned& run) {
    if (const auto* list = stmt.as_if<StatementList>()) {
        for (auto* child : list->list)
            if (child)
                activeWrites(*child, eval, writes, run);
    } else if (const auto* block = stmt.as_if<BlockStatement>();
               block && block->blockKind == StatementBlockKind::Sequential) {
        activeWrites(block->body, eval, writes, run);
    } else if (const auto* cond = stmt.as_if<ConditionalStatement>()) {
        const auto take = cond->conditions.size() == 1 && !cond->conditions[0].pattern
                              ? fixedBranch(*cond->conditions[0].expr, eval)
                              : std::nullopt;
        ++run;
        if (take != false)
            activeWrites(cond->ifTrue, eval, writes, run);
        ++run;
        if (cond->ifFalse && take != true)
            activeWrites(*cond->ifFalse, eval, writes, run);
        ++run;
    } else {
        // Writes outside a straight-line run still disqualify ambiguous updates.
        const auto* expression = stmt.as_if<ExpressionStatement>();
        const auto* direct = expression ? expression->expr.as_if<AssignmentExpression>() : nullptr;
        if (direct && direct->left().kind == ExpressionKind::NamedValue) {
            writes.push_back({&direct->left().as<NamedValueExpression>().symbol, direct, run});
            return;
        }
        if (!direct)
            ++run;
        std::vector<AssignInfo> items;
        collectAssignments(stmt, items);
        for (const auto& item : items)
            if (item.target)
                writes.push_back({item.target->getSymbolReference(), item.assignment, 0});
    }
}

const Symbol* named(const Expression& expr) {
    const auto* ref = expr.unwrapImplicitConversions().as_if<NamedValueExpression>();
    return ref ? &ref->symbol : nullptr;
}

std::optional<int> integer(const Expression& expr, EvalContext& eval) {
    const auto value = expr.eval(eval);
    if (!value.isInteger() || value.integer().hasUnknown())
        return std::nullopt;
    return value.integer().as<int>();
}

// Match exactly the input or its reflected Gray expression, including a
// one-argument function whose result uses that formal directly.
std::optional<bool> binaryCopy(const Expression& rhs, const Symbol& input, EvalContext& eval) {
    if (isPlainCopy(rhs) && named(rhs) == &input)
        return true;
    const auto* op = rhs.unwrapImplicitConversions().as_if<BinaryExpression>();
    if (!op || op->op != BinaryOperator::BinaryXor)
        return std::nullopt;
    auto gray = [&](const Expression& value, const Expression& shifted) {
        const auto* shift = shifted.unwrapImplicitConversions().as_if<BinaryExpression>();
        return named(value) == &input && shift && shift->op == BinaryOperator::LogicalShiftRight &&
               named(shift->left()) == &input && integer(shift->right(), eval) == 1;
    };
    if (gray(op->left(), op->right()) || gray(op->right(), op->left()))
        return false;
    return std::nullopt;
}
} // namespace

std::optional<PointerUpdate> reviewPointerUpdate(const slang::ast::Statement& body, const slang::ast::Symbol& pointer) {
    using namespace slang::ast;
    EvalContext eval(pointer);
    std::vector<Write> writes;
    unsigned run = 1;
    activeWrites(body, eval, writes, run);
    auto unique = [&](const Symbol* target, bool temporary = false) -> const Write* {
        const Write* found = nullptr;
        for (const auto& write : writes) {
            if (write.target != target)
                continue;
            const auto* a = write.assignment;
            if (!a || a->isCompound() || a->timingControl || a->isNonBlocking() == temporary ||
                named(a->left()) != target)
                return nullptr;
            if (!temporary && integer(a->right(), eval) == 0)
                continue;
            if (found || !write.run)
                return nullptr;
            found = &write;
        }
        return found;
    };
    const auto* output = unique(&pointer);
    if (!output)
        return std::nullopt;
    const auto width = output->assignment->left().type->getBitWidth();
    if (width < 2)
        return std::nullopt;
    const auto& rhs = output->assignment->right();
    for (const auto& tmp : writes) {
        if (&tmp == output)
            break;
        if (tmp.run != output->run || !tmp.target || !tmp.assignment || tmp.assignment->isNonBlocking() ||
            tmp.assignment->left().type->getBitWidth() != width || unique(tmp.target, true) != &tmp)
            continue;
        const auto* add = tmp.assignment->right().unwrapImplicitConversions().as_if<BinaryExpression>();
        if (!add || add->op != BinaryOperator::Add)
            continue;
        const auto* left = named(add->left());
        const auto* counter = left ? left : named(add->right());
        const auto step = integer(left ? add->right() : add->left(), eval);
        const auto* load = counter ? unique(counter) : nullptr;
        if (!load || load <= &tmp || load->run != tmp.run || counter == &pointer || !step || *step <= 0 ||
            load->assignment->left().type->getBitWidth() != width || !isPlainCopy(load->assignment->right()) ||
            named(load->assignment->right()) != tmp.target)
            continue;
        auto copy = binaryCopy(rhs, *tmp.target, eval);
        if (const auto* call = rhs.unwrapImplicitConversions().as_if<CallExpression>(); call && !call->isSystemCall()) {
            const auto* sub = std::get<0>(call->subroutine);
            if (!sub || !sub->returnValVar || sub->getArguments().size() != 1 || call->arguments().size() != 1 ||
                !call->arguments()[0] || !isPlainCopy(*call->arguments()[0]) ||
                named(*call->arguments()[0]) != tmp.target ||
                sub->getArguments()[0]->getType().getBitWidth() != width || call->type->getBitWidth() != width)
                continue;
            const auto* formal = sub->getArguments()[0];
            if (formal->direction != ArgumentDirection::In)
                continue;
            if (const auto* result = subroutineResult(*sub, *sub->returnValVar))
                copy = binaryCopy(*result, *formal, eval);
        }
        if (copy) {
            // Assignment to the temporary truncates the stride to the pointer width.
            const auto stride = width < std::numeric_limits<unsigned>::digits
                                    ? static_cast<int>(static_cast<unsigned>(*step) % (1u << width))
                                    : *step;
            return PointerUpdate{counter, stride, *copy, output->assignment};
        }
    }
    return std::nullopt;
}
} // namespace sv_cdccheck
