#include "sv-cdccheck/ast_utils.h"
#include "sv-cdccheck/types.h"
#include "slice_writers.h"
#include "PackedOperands.h"
#include "constant_branch.h"

#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/LiteralExpressions.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/TypeProvider.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/syntax/AllSyntax.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <ranges>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace sv_cdccheck {

const slang::ast::ValueSymbol& canonicalSignal(const slang::ast::ValueSymbol& symbol) {
    const auto* signal = &symbol;
    while (const auto* port = signal->as_if<slang::ast::ModportPortSymbol>()) {
        if (!port->internalSymbol || !slang::ast::ValueSymbol::isKind(port->internalSymbol->kind))
            break;
        signal = &port->internalSymbol->as<slang::ast::ValueSymbol>();
    }
    return *signal;
}

namespace {
const slang::ast::Expression* returnedValue(const slang::ast::Expression& expr);
}

const slang::ast::ValueSymbol* namedSignal(const slang::ast::Expression& expr) {
    const auto* named = throughGetters(expr).as_if<slang::ast::ValueExpressionBase>();
    return named ? &canonicalSignal(named->symbol) : nullptr;
}

const slang::ast::Expression& throughGetters(const slang::ast::Expression& expr, const slang::ast::Scope** scope) {
    const auto* value = &expr;
    while (const auto* returned = returnedValue(*value)) {
        if (scope)
            *scope = std::get<0>(value->as<slang::ast::CallExpression>().subroutine)->getParentScope();
        value = returned;
    }
    return *value;
}

const slang::ast::Expression* modportValue(const slang::ast::Expression& expr) {
    const auto* signal = namedSignal(expr);
    const auto* port = signal ? signal->as_if<slang::ast::ModportPortSymbol>() : nullptr;
    return port ? port->explicitConnection : nullptr;
}

const slang::ast::Expression* connectionOf(const slang::ast::InstanceSymbol& child,
                                           const slang::ast::PortConnection& conn) {
    using namespace slang::ast;
    const auto* bound = conn.getExpression();
    const auto* port = conn.port.as_if<PortSymbol>();
    if (child.arrayPath.empty() || !bound || bound->bad() || !port || port->direction == ArgumentDirection::Ref)
        return bound;
    // slang does not hand out the syntax of a connection, but the expressions in it have theirs. A name without
    // one is an implicit connection.
    const slang::syntax::SyntaxNode* node = nullptr;
    const Expression* name = nullptr;
    bound->visit(makeVisitor([&]<std::derived_from<Expression> E>(auto& self, const E& e) {
        if (node || name)
            return;
        node = e.syntax;
        if (!node && ValueExpressionBase::isKind(e.kind))
            name = &e;
        else if (!node)
            self.visitDefault(e);
    }));
    const slang::syntax::ExpressionSyntax* syntax = nullptr;
    for (; node && !slang::syntax::PortConnectionSyntax::isKind(node->kind); node = node->parent)
        if (slang::syntax::ExpressionSyntax::isKind(node->kind))
            syntax = &node->as<slang::syntax::ExpressionSyntax>();
    if (!name && !node) // the default value of the port
        return bound;

    // Without an instance in the context, slang cuts nothing.
    // shortcut: binds all of the connection again for each element, keep it if arrays of thousands are slow
    const ASTContext context(*child.getParentScope(), LookupLocation::after(child), ASTFlags::NonProcedural);
    auto* part = const_cast<Expression*>(name ? name : &Expression::bind(*syntax, context));
    const auto& type = port->getType();
    slang::SmallVector<slang::ConstantRange> dims;
    child.getArrayDimensions(dims);
    uint64_t count = 1;
    for (const auto& dim : dims)
        count *= dim.width();
    if (part->bad() || part->type->isEquivalent(type) ||
        part->type->getBitstreamWidth() != count * type.getBitstreamWidth()) // each element has all of it
        return name ? bound : &Expression::bindArgument(type, port->direction, {}, *syntax, context);

    // The left elements of an unpacked dimension belong to each other. The parts of a packed value go out from the
    // right, to the rightmost dimension first.
    auto& compilation = context.getCompilation();
    int32_t place = 0;
    for (size_t i = 0; i < dims.size(); ++i) {
        const auto size = int32_t(dims[i].width()), index = int32_t(child.arrayPath[i]);
        const auto at = dims[i].isLittleEndian() ? index : size - 1 - index; // from the right
        if (part->type->isUnpackedArray()) {
            const auto range = part->type->getFixedRange();
            part = &ElementSelectExpression::fromConstant(
                compilation, *part, range.isLittleEndian() ? range.right + at : range.right - at, context);
        } else {
            place = place * size + at;
        }
    }
    if (const auto width = int32_t(type.getBitWidth()); part->type->isIntegral())
        part =
            &Expression::buildPackedSelectTree(compilation, *part, {(place + 1) * width - 1, place * width}, context);
    return port->direction == ArgumentDirection::In ? part : &Expression::bindLValue(*part, type, context, {});
}

// The expression under the selects, members and conversions of `expr`.
static const slang::ast::Expression& rootOf(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    const auto* e = &expr;
    for (;;) {
        if (const auto* element = e->as_if<ElementSelectExpression>())
            e = &element->value();
        else if (const auto* range = e->as_if<RangeSelectExpression>())
            e = &range->value();
        else if (const auto* member = e->as_if<MemberAccessExpression>())
            e = &member->value();
        else if (const auto* conversion = e->as_if<ConversionExpression>())
            e = &conversion->operand();
        else
            return *e;
    }
}

bool namedByPath(const slang::ast::Expression& expr) {
    return rootOf(expr).kind == slang::ast::ExpressionKind::HierarchicalValue;
}

const slang::ast::ValueSymbol* targetSignal(const slang::ast::Expression& target) {
    return namedSignal(rootOf(target));
}

std::string registerPath(const std::string& path, const std::string& name, const slang::ast::Expression& target) {
    return namedByPath(target) ? name : path + "." + name;
}

std::string extractSignalName(const slang::ast::Expression& expr) {
    if (expr.kind == slang::ast::ExpressionKind::NamedValue) {
        auto& named = expr.as<slang::ast::NamedValueExpression>();
        return std::string(named.symbol.name);
    }
    if (expr.kind == slang::ast::ExpressionKind::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = extractSignalName(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == slang::ast::ExpressionKind::ElementSelect) {
        const auto& value = expr.as<slang::ast::ElementSelectExpression>().value();
        if (auto index = selectedIndices(expr, value)) {
            auto base = extractSignalName(value);
            if (!base.empty())
                return base + "[" + std::to_string(index->left) + "]";
        }
    }
    return "";
}

std::string generateBlockName(const slang::ast::GenerateBlockSymbol& block) {
    // A loop entry's own external name is genblk<slot>, which every loop
    // reuses, so two loops' entries would share one path.
    if (!block.arrayIndex)
        return block.getExternalName();
    const auto& array = block.getParentScope()->asSymbol().as<slang::ast::GenerateBlockArraySymbol>();
    return array.getExternalName() + "[" + block.arrayIndex->toString(slang::LiteralBase::Decimal, false) + "]";
}

// Keep a fixed row when the target is its member or a dynamically
// selected part. Different rows may belong to different clock domains.
static std::string extractLHSBaseName(const slang::ast::Expression& expr, bool keepRow = false) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
        return std::string(expr.as<slang::ast::NamedValueExpression>().symbol.name);
    case EK::HierarchicalValue:
        return namedSignal(expr)->getHierarchicalPath();
    case EK::MemberAccess: {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = extractLHSBaseName(member.value(), true);
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    case EK::ElementSelect: {
        const auto& select = expr.as<slang::ast::ElementSelectExpression>();
        auto base = extractLHSBaseName(select.value(), keepRow || !select.selector().getConstant());
        if (keepRow && !base.empty())
            if (const auto index = selectedIndices(select, select.value()))
                base += "[" + std::to_string(index->left) + "]";
        return base;
    }
    case EK::RangeSelect: {
        const auto& select = expr.as<slang::ast::RangeSelectExpression>();
        return extractLHSBaseName(select.value(), !select.left().getConstant());
    }
    default:
        return "";
    }
}

static std::string extractMemberReferenceName(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::NamedValue || expr.kind == EK::HierarchicalValue) {
        const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::TypeParameter ||
            symbol.kind == slang::ast::SymbolKind::EnumValue)
            return {};
        return expr.kind == EK::HierarchicalValue ? canonicalSignal(symbol).getHierarchicalPath()
                                                  : std::string(symbol.name);
    }
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = extractMemberReferenceName(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    return {};
}

std::vector<const slang::ast::Expression*> callReads(const slang::ast::CallExpression& call) {
    // A function's result depends on its arguments: `mix(a, b)` reads a and
    // b, and so do $signed(a) and $countones(a). A query about an argument's
    // type or shape does not read its value.
    if (call.isSystemCall()) {
        static constexpr std::string_view kQueries[] = {"$bits",      "$size",       "$left",
                                                        "$right",     "$low",        "$high",
                                                        "$increment", "$dimensions", "$unpacked_dimensions",
                                                        "$typename",  "$isunbounded"};
        if (std::find(std::begin(kQueries), std::end(kQueries), call.getSubroutineName()) != std::end(kQueries))
            return {};
    }
    const auto arguments = call.arguments();
    std::vector<const slang::ast::Expression*> reads(arguments.begin(), arguments.end());
    if (call.isSystemCall())
        if (const auto* with = std::get<1>(call.subroutine).getIteratorInfo().first)
            reads.push_back(with);
    return reads;
}

std::vector<const slang::ast::Expression*> inoutReads(const slang::ast::CallExpression& call) {
    std::vector<const slang::ast::Expression*> reads;
    const auto* sub = call.isSystemCall() ? nullptr : std::get<0>(call.subroutine);
    if (!sub)
        return reads;
    const auto formals = sub->getArguments();
    const auto actuals = call.arguments();
    for (size_t i = 0; i < formals.size() && i < actuals.size(); ++i)
        if (formals[i]->direction == slang::ast::ArgumentDirection::InOut && actuals[i])
            if (const auto* arg = actuals[i]->as_if<slang::ast::AssignmentExpression>(); arg && arg->isLValueArg())
                reads.push_back(&arg->left());
    return reads;
}

namespace {

// A net or variable of an instance: declared in its body or in a generate
// block there, not in a subroutine, a block, a class or a package.
bool instanceSignal(const slang::ast::Symbol& symbol) {
    using SK = slang::ast::SymbolKind;
    for (const auto* scope = symbol.getParentScope(); scope; scope = scope->asSymbol().getParentScope()) {
        const auto kind = scope->asSymbol().kind;
        if (kind == SK::InstanceBody)
            return true;
        if (kind != SK::GenerateBlock && kind != SK::GenerateBlockArray)
            return false;
    }
    return false;
}

// The interface of a virtual interface type is no instance of the design.
bool virtualInstance(const slang::ast::InstanceBodySymbol& body) {
    using namespace slang::ast;
    const auto* instance = body.parentInstance;
    const auto* scope = instance ? instance->getParentScope() : nullptr;
    if (!scope || body.getDefinition().definitionKind != DefinitionKind::Interface)
        return false;
    const auto* array = scope->asSymbol().as_if<InstanceArraySymbol>();
    const auto& path = instance->arrayPath;
    // The place that its name or index gives is a short cut in a scope with many instances.
    const bool found =
        array ? !path.empty() && path.back() < array->elements.size() && array->elements[path.back()] == instance
              : scope->find(instance->name) == instance;
    if (!found &&
        (array ? std::ranges::find(array->elements, instance) == array->elements.end()
               : std::ranges::none_of(scope->members(), [&](const Symbol& member) { return &member == instance; })))
        return true;
    while (scope && scope->asSymbol().kind != SymbolKind::InstanceBody)
        scope = scope->asSymbol().getParentScope();
    return scope && virtualInstance(scope->asSymbol().as<InstanceBodySymbol>());
}

// Declared in a module or interface, where its body names the signals of that instance.
// A package or class subroutine sees no signals by those names, so its body is not read.
bool instanceSubroutine(const slang::ast::SubroutineSymbol& sub) {
    using SK = slang::ast::SymbolKind;
    for (const auto* scope = sub.getParentScope(); scope; scope = scope->asSymbol().getParentScope()) {
        const auto& symbol = scope->asSymbol();
        if (symbol.kind == SK::InstanceBody)
            return !virtualInstance(symbol.as<slang::ast::InstanceBodySymbol>());
        if (symbol.kind != SK::GenerateBlock && symbol.kind != SK::GenerateBlockArray)
            return false;
    }
    return false;
}

const slang::ast::SubroutineSymbol* moduleCallee(const slang::ast::CallExpression& call) {
    if (call.isSystemCall())
        return nullptr;
    const auto* sub = std::get<0>(call.subroutine);
    return sub && instanceSubroutine(*sub) ? sub : nullptr;
}

// A `const ref` argument is only read.
bool canWrite(const slang::ast::FormalArgumentSymbol& formal) {
    return formal.direction != slang::ast::ArgumentDirection::In && !(formal.flags & slang::ast::VariableFlags::Const);
}

// What one subroutine body reads by itself, whatever the call's arguments:
// its reads of module signals and the module subroutines it calls.
struct BodySummary {
    struct Read {
        const slang::ast::Expression* expr;                 // with its selects
        const slang::ast::Expression* base;                 // what it selects from
        std::vector<const slang::ast::Expression*> indices; // its dynamic indices
    };
    std::vector<Read> reads;
    std::vector<const slang::ast::CallExpression*> calls;
    std::vector<const slang::ast::SubroutineSymbol*> callees; // also those outside a module
    std::vector<const slang::ast::ValueSymbol*> written; // variables and formals the body writes
    std::vector<const slang::ast::ValueSymbol*> tested;  // formals a branch decision reads
};

class BodySummarizer : public slang::ast::ASTVisitor<BodySummarizer, true, true> {
public:
    BodySummary summary;

    void handle(const slang::ast::CallExpression& call) {
        for (const auto* arg : callReads(call))
            if (arg)
                arg->visit(*this);
        const auto* sub = call.isSystemCall() ? nullptr : std::get<0>(call.subroutine);
        if (sub) {
            summary.callees.push_back(sub);
            const auto formals = sub->getArguments();
            for (size_t i = 0; i < formals.size() && i < call.arguments().size(); ++i)
                if (canWrite(*formals[i]) && call.arguments()[i])
                    written(*call.arguments()[i]);
        }
        if (moduleCallee(call))
            summary.calls.push_back(&call);
    }
    void handle(const slang::ast::UnaryExpression& expr) {
        using UO = slang::ast::UnaryOperator;
        if (expr.op == UO::Preincrement || expr.op == UO::Predecrement || expr.op == UO::Postincrement ||
            expr.op == UO::Postdecrement)
            written(expr.operand());
        visitDefault(expr);
    }
    void test(const slang::ast::Expression& expr) {
        expr.visit(slang::ast::makeVisitor([&](auto&, const slang::ast::NamedValueExpression& ref) {
            if (ref.symbol.kind == slang::ast::SymbolKind::FormalArgument)
                summary.tested.push_back(&ref.symbol);
        }));
    }
    void handle(const slang::ast::ConditionalStatement& stmt) {
        for (const auto& condition : stmt.conditions)
            test(*condition.expr);
        visitDefault(stmt);
    }
    void handle(const slang::ast::CaseStatement& stmt) {
        test(stmt.expr);
        for (const auto& group : stmt.items)
            for (const auto* item : group.expressions)
                if (item)
                    test(*item);
        visitDefault(stmt);
    }
    void handle(const slang::ast::VariableDeclStatement& decl) {
        if (const auto* init = decl.symbol.getInitializer())
            init->visit(*this);
    }
    void handle(const slang::ast::AssignmentExpression& assign) {
        // A written target is no read, but its dynamic index is, and
        // `x += y` reads x.
        written(assign.left());
        if (assign.isCompound())
            assign.left().visit(*this);
        else
            visitWriteIndices(assign.left(), *this);
        assign.right().visit(*this);
    }
    void handle(const slang::ast::NamedValueExpression& expr) { read(expr); }
    void handle(const slang::ast::HierarchicalValueExpression& expr) { read(expr); }
    void handle(const slang::ast::MemberAccessExpression& expr) { read(expr); }
    void handle(const slang::ast::ElementSelectExpression& expr) { read(expr); }
    void handle(const slang::ast::RangeSelectExpression& expr) { read(expr); }

    // What a select or member chain selects from; its dynamic indices,
    // which may read locals, go to `indices`.
    static const slang::ast::Expression& chainBase(const slang::ast::Expression& expr,
                                                   std::vector<const slang::ast::Expression*>& indices) {
        using EK = slang::ast::ExpressionKind;
        const auto* part = &expr;
        while (true) {
            if (part->kind == EK::MemberAccess) {
                part = &part->as<slang::ast::MemberAccessExpression>().value();
            } else if (part->kind == EK::ElementSelect) {
                const auto& select = part->as<slang::ast::ElementSelectExpression>();
                if (!select.selector().getConstant())
                    indices.push_back(&select.selector());
                part = &select.value();
            } else if (part->kind == EK::RangeSelect) {
                const auto& select = part->as<slang::ast::RangeSelectExpression>();
                for (const auto* bound : {&select.left(), &select.right()})
                    if (!bound->getConstant())
                        indices.push_back(bound);
                part = &select.value();
            } else {
                return *part;
            }
        }
    }

    static void visitWriteIndices(const slang::ast::Expression& target, auto& visitor) {
        if (const auto list = targetList(target); !list.parts.empty()) {
            for (const auto* part : list.parts)
                if (part)
                    visitWriteIndices(*part, visitor);
            return;
        }
        std::vector<const slang::ast::Expression*> indices;
        chainBase(target, indices);
        for (const auto* index : indices)
            index->visit(visitor);
    }

private:
    void written(const slang::ast::Expression& target) {
        if (const auto* assign = target.as_if<slang::ast::AssignmentExpression>())
            return written(assign->left());
        if (const auto list = targetList(target); !list.parts.empty()) {
            for (const auto* part : list.parts)
                if (part)
                    written(*part);
            return;
        }
        std::vector<const slang::ast::Expression*> indices;
        if (const auto* ref = chainBase(target, indices).as_if<slang::ast::ValueExpressionBase>())
            summary.written.push_back(&ref->symbol);
    }

    // A read of a module signal is kept with its selects; its dynamic
    // indices are read on their own too, as they may read module signals.
    void read(const slang::ast::Expression& expr) {
        using EK = slang::ast::ExpressionKind;
        std::vector<const slang::ast::Expression*> indices;
        const auto& base = chainBase(expr, indices);
        if (base.kind == EK::HierarchicalValue ||
            (base.kind == EK::NamedValue && instanceSignal(base.as<slang::ast::NamedValueExpression>().symbol))) {
            // The same bits read again add nothing.
            if (!indices.empty() || seen_.insert(readKey(expr)).second)
                summary.reads.push_back({&expr, &base, indices});
        } else if (base.kind != EK::NamedValue)
            base.visit(*this);
        for (const auto* index : indices)
            index->visit(*this);
    }

    // The signal a read with constant selects names, and the selects.
    static std::string readKey(const slang::ast::Expression& expr) {
        using EK = slang::ast::ExpressionKind;
        std::string key;
        const auto* part = &expr;
        for (;;) {
            if (const auto* member = part->as_if<slang::ast::MemberAccessExpression>()) {
                key += "." + std::string(member->member.name);
                part = &member->value();
            } else if (const auto* element = part->as_if<slang::ast::ElementSelectExpression>()) {
                key += "[" + element->selector().getConstant()->toString() + "]";
                part = &element->value();
            } else if (const auto* range = part->as_if<slang::ast::RangeSelectExpression>()) {
                key += "[" + range->left().getConstant()->toString() + ":" + range->right().getConstant()->toString() +
                       std::to_string(int(range->getSelectionKind())) + "]";
                part = &range->value();
            } else {
                break;
            }
        }
        const auto& symbol = part->as<slang::ast::ValueExpressionBase>().symbol;
        return std::to_string(reinterpret_cast<uintptr_t>(&symbol)) + (part->kind == EK::HierarchicalValue ? "h" : "") +
               key;
    }

    std::unordered_set<std::string> seen_;
};

// One value a body can leave in a variable, and the conditions it depends
// on. No value: the body writes it in a way the replay does not follow.
struct BodyWrite {
    const slang::ast::Expression* value;
    std::vector<const slang::ast::Expression*> guards;
    bool operator==(const BodyWrite&) const = default;
};
using BodyState = std::unordered_map<const slang::ast::ValueSymbol*, std::vector<BodyWrite>>;

bool declaredIn(const slang::ast::Symbol& symbol, const slang::ast::SubroutineSymbol& sub) {
    for (const auto* scope = symbol.getParentScope(); scope; scope = scope->asSymbol().getParentScope())
        if (&scope->asSymbol() == &sub)
            return true;
    return false;
}

} // namespace

struct BoundTask {
    const slang::ast::Statement* body = nullptr;
    bool opaque = false; // the body still calls a function that writes signals
    std::span<const slang::ast::ValueSymbol* const> used;
};

struct SubroutineReadsCacheData {
    bool deepTasks = false;
    std::unordered_map<const slang::ast::SubroutineSymbol*, BodySummary> summaries;
    std::unordered_map<const slang::ast::CallExpression*, std::vector<BodyRead>> calls;
    std::unordered_map<const slang::ast::Expression*, BoundTask> task_writes;
    std::vector<TaskLimit> task_limits;
    std::unordered_map<const slang::ast::SubroutineSymbol*, std::optional<BodyState>> results;
    std::unordered_map<std::string, std::optional<BodyState>> replays;          // by subroutine and fixed arguments
    std::unordered_map<const void*, std::optional<TaskOutputReads>> task_reads; // by call, or by one output
    std::unordered_map<const slang::ast::SubroutineSymbol*, const slang::ast::Expression*> returned;
    std::unordered_map<const slang::ast::Statement*, bool> moved_counters; // by loop
};

namespace {

thread_local SubroutineReadsCacheData* g_subroutine_cache = nullptr;
thread_local const slang::ast::AssignmentExpression* g_call_output = nullptr;
thread_local std::span<const FixedIndex> g_fixed_indices;

const BodySummary& summaryOf(const slang::ast::SubroutineSymbol& sub, BodySummary& uncached) {
    auto summarize = [&](BodySummary& into) {
        BodySummarizer summarizer;
        sub.getBody().visit(summarizer);
        // Another module has the body of an extern routine of an interface.
        if (const auto* proto = sub.flags.has(slang::ast::MethodFlags::InterfaceExtern) ? sub.getPrototype() : nullptr)
            for (const auto* impl = proto->getFirstExternImpl(); impl; impl = impl->getNextImpl())
                impl->impl->getBody().visit(summarizer);
        into = std::move(summarizer.summary);
    };
    if (!g_subroutine_cache) {
        summarize(uncached);
        return uncached;
    }
    auto [it, fresh] = g_subroutine_cache->summaries.try_emplace(&sub);
    if (fresh)
        summarize(it->second);
    return it->second;
}

// Whether `test` holds for the summary of a routine or of one that it calls.
bool anySummary(const slang::ast::SubroutineSymbol& sub, std::set<const slang::ast::SubroutineSymbol*>& seen,
                const auto& test) {
    if (!seen.insert(&sub).second)
        return false;
    BodySummary uncached;
    const auto& summary = summaryOf(sub, uncached);
    return test(sub, summary) ||
           std::ranges::any_of(summary.callees, [&](const auto* callee) { return anySummary(*callee, seen, test); });
}

// The value that a function always returns, as in `return a;`.
static const slang::ast::Expression* onlyResult(const slang::ast::SubroutineSymbol& sub) {
    using namespace slang::ast;
    if (!instanceSubroutine(sub))
        return nullptr;
    const auto* body = &sub.getBody();
    while (const auto* block = body->as_if<BlockStatement>())
        body = &block->body;
    if (const auto* list = body->as_if<StatementList>(); list && list->list.size() == 1)
        body = list->list.front();
    const auto* result = body->as_if<ReturnStatement>();
    const auto* run = body->as_if<ExpressionStatement>();
    const auto* assign = run ? run->expr.as_if<AssignmentExpression>() : nullptr;
    const auto* target = assign && !assign->isCompound() ? assign->left().as_if<ValueExpressionBase>() : nullptr;
    const auto* value = result                                          ? result->expr
                        : target && &target->symbol == sub.returnValVar ? &assign->right()
                                                                        : nullptr;
    std::set<const SubroutineSymbol*> seen;
    const bool recursive = value && anySummary(sub, seen, [&](const auto&, const BodySummary& summary) {
                               return std::ranges::find(summary.callees, &sub) != summary.callees.end();
                           });
    return recursive ? nullptr : value;
}

const slang::ast::Expression* returnedValue(const slang::ast::Expression& expr) {
    const auto* call = expr.as_if<slang::ast::CallExpression>();
    if (!call || call->isSystemCall() || !call->arguments().empty() || call->thisClass())
        return nullptr;
    const auto& sub = *std::get<0>(call->subroutine);
    if (!g_subroutine_cache)
        return onlyResult(sub);
    if (const auto known = g_subroutine_cache->returned.find(&sub); known != g_subroutine_cache->returned.end())
        return known->second;
    return g_subroutine_cache->returned[&sub] = onlyResult(sub);
}

// Output arguments have their own analysis at the call. Only these writes
// are lost when the body cannot be expanded.
bool writesSignals(const slang::ast::SubroutineSymbol& sub, std::set<const slang::ast::SubroutineSymbol*>& seen) {
    return anySummary(sub, seen, [&](const auto& routine, const BodySummary& summary) {
        return std::ranges::any_of(summary.written, [&](const slang::ast::ValueSymbol* symbol) {
            using SK = slang::ast::SymbolKind;
            const auto* port = symbol->as_if<slang::ast::FormalArgumentSymbol>();
            const auto scope = symbol->getParentScope()->asSymbol().kind;
            return instanceSignal(*symbol) || scope == SK::Package || scope == SK::CompilationUnit ||
                   // What a nested call writes by reference is in the summary of its caller.
                   (port && port->direction == slang::ast::ArgumentDirection::Ref && &routine == &sub);
        });
    });
}

// Whether a call writes one of its arguments.
bool hasOutput(const slang::ast::CallExpression& call) {
    return std::ranges::any_of(call.arguments(), [](const auto* arg) {
        const auto* output = arg->template as_if<slang::ast::AssignmentExpression>();
        return output && output->isLValueArg();
    });
}

// Whether a function or system call in `expr` writes signals.
bool callsWriter(const slang::ast::Expression& expr) {
    bool found = false;
    expr.visit(slang::ast::makeVisitor([&](auto& visitor, const slang::ast::CallExpression& call) {
        std::set<const slang::ast::SubroutineSymbol*> seen; // a reference counts for the routine called here only
        found |= hasOutput(call) || (!call.isSystemCall() && writesSignals(*std::get<0>(call.subroutine), seen));
        visitor.visitDefault(call);
    }));
    return found;
}

// Whether a function that `expr` calls can keep a value from one call to the next.
bool keepsState(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    std::set<const SubroutineSymbol*> seen;
    bool found = false;
    auto enter = [&](auto& self, const CallExpression& call) -> void {
        const auto* sub = moduleCallee(call);
        if (!sub || !seen.insert(sub).second)
            return;
        BodySummary uncached;
        const auto& summary = summaryOf(*sub, uncached);
        found |= sub->defaultLifetime == VariableLifetime::Static ||
                 std::ranges::any_of(summary.written, [&](const ValueSymbol* symbol) {
                     const auto* local = symbol->as_if<VariableSymbol>();
                     return local && local->lifetime == VariableLifetime::Static && declaredIn(*local, *sub);
                 });
        for (const auto* inner : summary.calls)
            self(self, *inner);
    };
    expr.visit(makeVisitor([&](auto& visitor, const CallExpression& call) {
        enter(enter, call);
        visitor.visitDefault(call);
    }));
    return found;
}

// The input arguments of a call whose values are constant there.
using Bindings = std::vector<std::pair<const slang::ast::ValueSymbol*, slang::ConstantValue>>;

// The value of `expr` with `bindings` holding the arguments it may read;
// nullopt when it is not constant.
std::optional<slang::ConstantValue> constantValue(const slang::ast::Expression& expr, const Bindings& bindings,
                                                  const slang::ast::Scope& scope) {
    if (const auto* value = expr.getConstant())
        return *value;
    slang::ast::EvalContext context(slang::ast::ASTContext(scope, slang::ast::LookupLocation::max));
    context.pushEmptyFrame();
    for (const auto& [formal, value] : bindings)
        context.createLocal(formal, value);
    auto value = expr.eval(context);
    if (!value)
        return std::nullopt;
    return value;
}

Bindings bindArguments(const slang::ast::CallExpression& call, const slang::ast::SubroutineSymbol& callee,
                       const Bindings& outer, const slang::ast::Scope& scope) {
    Bindings bindings;
    const auto formals = callee.getArguments();
    const auto actuals = call.arguments();
    for (size_t i = 0; i < formals.size() && i < actuals.size(); ++i)
        if (formals[i]->direction == slang::ast::ArgumentDirection::In && actuals[i])
            if (auto value = constantValue(*actuals[i], outer, scope))
                bindings.emplace_back(formals[i], std::move(*value));
    return bindings;
}

struct Expansion {
    std::vector<const slang::ast::SubroutineSymbol*> active; // being expanded, to see recursion
    std::unordered_set<std::string> done;                    // (subroutine, bindings) expanded
};

// Whether every select of `expr` names bits in range with `fixed` indices.
bool selectsResolve(const slang::ast::Expression& expr, std::span<const FixedIndex> fixed) {
    using EK = slang::ast::ExpressionKind;
    const FixedIndices scope(fixed);
    for (const auto* part = &expr;;) {
        if (part->kind == EK::MemberAccess) {
            part = &part->as<slang::ast::MemberAccessExpression>().value();
            continue;
        }
        if (part->kind != EK::ElementSelect && part->kind != EK::RangeSelect)
            return true;
        const auto& value = part->kind == EK::ElementSelect ? part->as<slang::ast::ElementSelectExpression>().value()
                                                            : part->as<slang::ast::RangeSelectExpression>().value();
        if (!selectedIndices(*part, value))
            return false;
        part = &value;
    }
}

// The body reads of `sub` called with `bindings`, and of the subroutines it
// calls. An index the bindings fix keeps the bits it selects.
void expand(const slang::ast::SubroutineSymbol& sub, Bindings bindings, std::vector<BodyRead>& out, Expansion& state) {
    // Past this many distinct expansions, arguments no longer make one.
    constexpr size_t kMaxExpansions = 4096;
    BodySummary uncached;
    const auto& summary = summaryOf(sub, uncached);
    // A formal the body writes does not keep the call's value at its reads.
    std::erase_if(bindings, [&](const auto& binding) {
        return std::find(summary.written.begin(), summary.written.end(), binding.first) != summary.written.end();
    });
    // A recursive call is expanded once, with no argument fixed.
    const bool recursive = std::find(state.active.begin(), state.active.end(), &sub) != state.active.end();
    const bool bound = !recursive && !bindings.empty() && state.done.size() < kMaxExpansions;
    std::string key = std::to_string(reinterpret_cast<uintptr_t>(&sub));
    if (bound)
        for (const auto& [formal, value] : bindings)
            key += '|' + std::to_string(reinterpret_cast<uintptr_t>(formal)) + '=' + value.toString();
    if (!state.done.insert(std::move(key)).second)
        return;
    for (const auto& read : summary.reads) {
        std::vector<FixedIndex> fixed;
        for (const auto* index : bound ? read.indices : std::vector<const slang::ast::Expression*>{}) {
            const auto value = constantValue(*index, bindings, sub);
            const auto number = value && value->isInteger() && !value->integer().hasUnknown()
                                    ? value->integer().as<int32_t>()
                                    : std::nullopt;
            if (!number)
                break;
            fixed.emplace_back(index, *number);
        }
        if (fixed.size() == read.indices.size() && selectsResolve(*read.expr, fixed))
            out.push_back({read.expr, std::move(fixed)});
        else
            out.push_back({read.base, {}});
    }
    state.active.push_back(&sub);
    for (const auto* call : summary.calls) {
        const auto& callee = *std::get<0>(call->subroutine);
        expand(callee, bound ? bindArguments(*call, callee, bindings, sub) : Bindings{}, out, state);
    }
    state.active.pop_back();
}

} // namespace

FixedIndices::FixedIndices(std::span<const FixedIndex> fixed) : saved_(g_fixed_indices) {
    g_fixed_indices = fixed;
}
FixedIndices::~FixedIndices() {
    g_fixed_indices = saved_;
}

SubroutineReadsCache::SubroutineReadsCache(bool deepTasks)
    : data_(std::make_unique<SubroutineReadsCacheData>()), saved_(g_subroutine_cache) {
    data_->deepTasks = deepTasks;
    g_subroutine_cache = data_.get();
}
SubroutineReadsCache::~SubroutineReadsCache() {
    g_subroutine_cache = saved_;
}

std::span<const TaskLimit> SubroutineReadsCache::taskLimits() const {
    return data_->task_limits;
}

std::vector<BodyRead> subroutineReads(const slang::ast::CallExpression& call) {
    if (g_subroutine_cache)
        if (const auto it = g_subroutine_cache->calls.find(&call); it != g_subroutine_cache->calls.end())
            return it->second;
    std::vector<BodyRead> reads;
    if (const auto* sub = moduleCallee(call)) {
        BodySummary uncached;
        const auto& summary = summaryOf(*sub, uncached);
        // Arguments matter only to fix an index here or in a callee.
        const bool indexed =
            !summary.calls.empty() || std::any_of(summary.reads.begin(), summary.reads.end(),
                                                  [](const auto& read) { return !read.indices.empty(); });
        Expansion state;
        expand(*sub, indexed ? bindArguments(call, *sub, {}, *sub) : Bindings{}, reads, state);
    }
    if (g_subroutine_cache)
        g_subroutine_cache->calls.emplace(&call, reads);
    return reads;
}

std::span<const slang::ast::Expression* const> positionalOperands(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    switch (expr.kind) {
    case ExpressionKind::Concatenation:
        return expr.as<ConcatenationExpression>().operands();
    case ExpressionKind::SimpleAssignmentPattern:
        return expr.as<SimpleAssignmentPatternExpression>().elements();
    case ExpressionKind::StructuredAssignmentPattern:
        return expr.as<StructuredAssignmentPatternExpression>().elements();
    case ExpressionKind::ReplicatedAssignmentPattern:
        return expr.as<ReplicatedAssignmentPatternExpression>().elements();
    default:
        return {};
    }
}

TargetList targetList(const slang::ast::Expression& target) {
    using namespace slang::ast;
    TargetList list;
    if (const auto* streams = target.as_if<StreamingConcatenationExpression>()) {
        list.ordered = false;
        for (const auto& stream : streams->streams())
            list.parts.push_back(stream.operand);
    }
    for (const auto* part : positionalOperands(target)) {
        // slang has `x = <the bits for it>` for the element `x` of a pattern, with a conversion if x has another width.
        const auto* element = part ? part->as_if<AssignmentExpression>() : nullptr;
        list.parts.push_back(element ? &element->left() : part);
        list.ordered &= !element || element->right().kind == ExpressionKind::EmptyArgument;
    }
    return list;
}

void collectReferencedSignals(const slang::ast::Expression& expr,
                              std::vector<std::string>& signals) {
    switch (expr.kind) {
        case slang::ast::ExpressionKind::NamedValue:
        case slang::ast::ExpressionKind::HierarchicalValue: {
            auto& named = expr.as<slang::ast::ValueExpressionBase>();
            // Filter out compile-time constants (parameters, enum
            // values, type parameters). They are NOT runtime fanin
            // signals and counting them inflates fanin.size(), which
            // breaks the relaxed sync_verifier::findNextFF check
            // (`fanin.size() <= 1`) for any FF that resets to a
            // parameter -- the OpenTitan prim_flop pattern
            // `q_o <= ResetValue` in particular.
            switch (named.symbol.kind) {
                case slang::ast::SymbolKind::Parameter:
                case slang::ast::SymbolKind::TypeParameter:
                case slang::ast::SymbolKind::EnumValue:
                case slang::ast::SymbolKind::Iterator: // stands for the elements of an array that is read too
                    return;
                default:
                    break;
            }
            // For hierarchical references (`u_sync.q` from parent),
            // push the FULL hierarchical path so the connectivity
            // tracker can resolve the FFNode directly via
            // output_map. The leaf name "q" alone is ambiguous when
            // multiple submodules share the same internal signal
            // name. NamedValue stays at the leaf.
            std::string name;
            if (expr.kind == slang::ast::ExpressionKind::HierarchicalValue) {
                name = canonicalSignal(named.symbol).getHierarchicalPath();
            } else {
                name = std::string(named.symbol.name);
            }
            if (std::find(signals.begin(), signals.end(), name) == signals.end())
                signals.push_back(std::move(name));
            return;
        }
        case slang::ast::ExpressionKind::UnaryOp: {
            auto& unary = expr.as<slang::ast::UnaryExpression>();
            collectReferencedSignals(unary.operand(), signals);
            return;
        }
        case slang::ast::ExpressionKind::BinaryOp: {
            auto& binary = expr.as<slang::ast::BinaryExpression>();
            collectReferencedSignals(binary.left(), signals);
            collectReferencedSignals(binary.right(), signals);
            return;
        }
        case slang::ast::ExpressionKind::ConditionalOp: {
            auto& cond = expr.as<slang::ast::ConditionalExpression>();
            if (const auto* chosen = cond.knownSide()) {
                collectReferencedSignals(*chosen, signals);
                return;
            }
            for (auto& condition : cond.conditions)
                collectReferencedSignals(*condition.expr, signals);
            collectReferencedSignals(cond.left(), signals);
            collectReferencedSignals(cond.right(), signals);
            return;
        }
        case slang::ast::ExpressionKind::Inside: {
            const auto& inside = expr.as<slang::ast::InsideExpression>();
            collectReferencedSignals(inside.left(), signals);
            for (const auto* range : inside.rangeList())
                collectReferencedSignals(*range, signals);
            return;
        }
        case slang::ast::ExpressionKind::ValueRange: {
            const auto& range = expr.as<slang::ast::ValueRangeExpression>();
            collectReferencedSignals(range.left(), signals);
            collectReferencedSignals(range.right(), signals);
            return;
        }
        case slang::ast::ExpressionKind::SimpleAssignmentPattern:
        case slang::ast::ExpressionKind::StructuredAssignmentPattern:
        case slang::ast::ExpressionKind::ReplicatedAssignmentPattern:
        case slang::ast::ExpressionKind::Concatenation:
            for (const auto* op : positionalOperands(expr))
                if (op)
                    collectReferencedSignals(*op, signals);
            return;
        case slang::ast::ExpressionKind::Replication: {
            // `{N{expr}}` -- the count is a constant in synthesizable
            // RTL, so the only signals come from the replicated body.
            auto& rep = expr.as<slang::ast::ReplicationExpression>();
            collectReferencedSignals(rep.concat(), signals);
            return;
        }
        case slang::ast::ExpressionKind::ElementSelect: {
            auto& sel = expr.as<slang::ast::ElementSelectExpression>();
            collectReferencedSignals(sel.value(), signals);
            return;
        }
        case slang::ast::ExpressionKind::RangeSelect: {
            auto& sel = expr.as<slang::ast::RangeSelectExpression>();
            collectReferencedSignals(sel.value(), signals);
            return;
        }
        case slang::ast::ExpressionKind::MemberAccess: {
            auto name = extractMemberReferenceName(expr);
            // A field of an array entry has the name of the array.
            if (name.empty())
                collectReferencedSignals(expr.as<slang::ast::MemberAccessExpression>().value(), signals);
            else if (std::find(signals.begin(), signals.end(), name) == signals.end())
                signals.push_back(std::move(name));
            return;
        }
        case slang::ast::ExpressionKind::Conversion: {
            auto& conv = expr.as<slang::ast::ConversionExpression>();
            collectReferencedSignals(conv.operand(), signals);
            return;
        }
        case slang::ast::ExpressionKind::Assignment: { // `(t = a)` has the value of a
            const auto& assign = expr.as<slang::ast::AssignmentExpression>();
            if (assign.isCompound())
                collectReferencedSignals(assign.left(), signals);
            collectReferencedSignals(assign.right(), signals);
            return;
        }
        case slang::ast::ExpressionKind::Call: {
            const auto& call = expr.as<slang::ast::CallExpression>();
            const auto task = taskOutputReads(call);
            for (const auto* arg : task ? task->arguments : callReads(call))
                if (arg)
                    collectReferencedSignals(*arg, signals);
            // No output taskOutputReads follows reads an inout's incoming value.
            if (!task)
                for (const auto* arg : inoutReads(call))
                    collectReferencedSignals(*arg, signals);
            for (const auto& read : subroutineReads(call))
                if (!task || task->keeps(*read.expr))
                    collectReferencedSignals(*read.expr, signals);
            return;
        }
        default:
            return;
    }
}

using TargetEmit = std::function<void(std::string, std::vector<std::string>, const slang::ast::Expression&,
                                      const slang::ast::Expression*)>;

// The width of all `parts` together. Zero if one of them has none.
static uint64_t widthOf(std::span<const slang::ast::Expression* const> parts) {
    uint64_t width = 0;
    for (const auto* part : parts) {
        const uint64_t bits = part && part->type ? part->type->getBitWidth() : 0;
        if (!bits)
            return 0;
        width += bits;
    }
    return width;
}

// Adds the signals in the bits [lo, hi) of `value`. Returns the operand that is exactly these bits, if there is one.
static const slang::ast::Expression* collectSignalsAt(const slang::ast::Expression& value, uint64_t lo, uint64_t hi,
                                                      std::vector<std::string>& signals) {
    const auto parts = positionalOperands(value);
    auto top = widthOf(parts);
    if (!top) {
        collectReferencedSignals(value, signals);
        return !lo && hi == value.type->getBitWidth() ? &value : nullptr;
    }
    const slang::ast::Expression* same = nullptr;
    for (const auto* part : svlens::inDeclarationOrder(value, parts)) {
        const auto low = top - part->type->getBitWidth();
        if (low < hi && lo < top) {
            const auto* found = collectSignalsAt(*part, std::max(lo, low) - low, std::min(hi, top) - low, signals);
            same = low <= lo && hi <= top ? found : nullptr;
        }
        top = low;
    }
    return same;
}

// Every register that a write target names takes all of `signals`, or those of `value` that lie at its bits.
static void broadcast(const slang::ast::Expression& target, const std::vector<std::string>& signals,
                      const TargetEmit& emit, const slang::ast::Expression* value = nullptr, uint64_t low = 0) {
    if (std::string base = extractLHSBaseName(target); !base.empty()) {
        std::vector<std::string> own;
        const auto* same = value ? collectSignalsAt(*value, low, low + target.type->getBitWidth(), own) : nullptr;
        emit(std::move(base), value ? std::move(own) : signals, target, same);
        return;
    }
    const auto [parts, ordered] = targetList(target);
    auto top = low + widthOf(parts);
    if (!ordered || top == low)
        value = nullptr;
    for (const auto* part : parts) {
        if (value)
            top -= part->type->getBitWidth();
        if (part)
            broadcast(*part, signals, emit, value, top);
    }
}

// Recursive helper: paired LHS/RHS expressions are split positional
// when both are same-arity, width-matching concatenations or patterns; otherwise
// the RHS is broadcast to every leaf in the LHS subtree. Recursion
// handles arbitrary nesting depth (`{{{a,b},{c,d}},{e,f}}`).
// Round 13: replaces the previous 2-level hand-inlined version that
// would silently fall through to broadcast on 3+ levels.
//
// Depth guard: synthesizable RTL never nests concats more than a
// handful of levels (3-4 in the wildest cases). At MAX_DEPTH the
// helper falls through to broadcast rather than recursing further,
// preventing stack exhaustion on adversarial input.
static constexpr int kMaxConcatDepth = 64;

static void splitConcatPair(const slang::ast::Expression& lhs, const slang::ast::Expression& rhs,
                            const TargetEmit& emit, int depth = 0) {
    std::vector<std::string> rhs_signals;
    // Single-target LHS path: NamedValue / ElementSelect /
    // RangeSelect drilled to its base register name.
    if (std::string base = extractLHSBaseName(lhs); depth < kMaxConcatDepth && !base.empty()) {
        collectReferencedSignals(rhs, rhs_signals);
        emit(std::move(base), std::move(rhs_signals), lhs, &rhs);
        return;
    }

    // Positional matching only when RHS is also a same-arity,
    // width-matching list. Defensive null guard on the
    // type pointers covers slang error-recovery cases.
    const auto [lhs_ops, ordered] = targetList(lhs);
    const auto rhs_ops = svlens::inDeclarationOrder(rhs, positionalOperands(rhs));
    bool positional = depth < kMaxConcatDepth && ordered && !lhs_ops.empty() && rhs_ops.size() == lhs_ops.size();
    for (size_t i = 0; positional && i < lhs_ops.size(); ++i)
        positional = lhs_ops[i] && rhs_ops[i] && lhs_ops[i]->type && rhs_ops[i]->type &&
                     lhs_ops[i]->type->getBitWidth() == rhs_ops[i]->type->getBitWidth();
    if (positional) {
        for (size_t i = 0; i < lhs_ops.size(); ++i)
            splitConcatPair(*lhs_ops[i], *rhs_ops[i], emit, depth + 1);
        return;
    }

    // Fallback: broadcast the full RHS fanin to every leaf name in
    // the LHS subtree (recursing into nested concats so a 3-level
    // LHS still sees all its leaves named).
    collectReferencedSignals(rhs, rhs_signals);
    const auto width = widthOf(positionalOperands(rhs));
    broadcast(lhs, rhs_signals, emit, width && width == widthOf(lhs_ops) ? &rhs : nullptr);
}

std::optional<PackedShift> packedShift(const slang::ast::AssignmentExpression& assign) {
    using namespace slang::ast;
    const auto* lhs = assign.left().as_if<ConcatenationExpression>();
    const auto* rhs = assign.right().as_if<ConcatenationExpression>();
    if (!assign.isNonBlocking() || !lhs || !rhs || lhs->operands().size() != 2 || rhs->operands().size() != 2)
        return std::nullopt;
    const auto left = lhs->operands(), right = rhs->operands();
    for (const auto* part : {left[0], left[1], right[0], right[1]})
        if (!part || !namedSignal(*part) || !part->type || !part->type->isIntegral())
            return std::nullopt;
    const auto* pipe = namedSignal(*left[1]);
    const auto* tail = namedSignal(*left[0]);
    const auto* input = namedSignal(*right[1]);
    const auto word = left[0]->type->getBitWidth();
    const auto width = left[1]->type->getBitWidth();
    if (pipe != namedSignal(*right[0]) || pipe == input || tail == pipe || tail == input || !word ||
        word != right[1]->type->getBitWidth() || width <= word || width % word)
        return std::nullopt;
    return PackedShift{left[0], left[1], right[0], static_cast<int>(width / word)};
}

void splitAssignmentTargets(const slang::ast::AssignmentExpression& assign, const TargetEmit& emit) {
    if (const auto shift = packedShift(assign)) {
        splitConcatPair(*shift->tail, *shift->previous, emit);
        splitConcatPair(*shift->pipe, assign.right(), emit);
        return;
    }
    // Keep gate analysis and fanin tracing on the same live arm. Do not
    // skip conversions or mistake a selected slice for a whole-register copy.
    using namespace slang::ast;
    const auto* mux = assign.right().as_if<ConditionalExpression>();
    if (mux && assign.isNonBlocking() && !assign.timingControl && !assign.isCompound() && namedSignal(assign.left())) {
        if (const auto known = constantBranch(*mux)) {
            const auto& selected = *known ? mux->left() : mux->right();
            if (namedSignal(selected) && selected.type->isSimpleBitVector() &&
                selected.type->isEquivalent(*assign.left().type)) {
                splitConcatPair(assign.left(), selected, emit);
                return;
            }
        }
    }
    splitConcatPair(assign.left(), assign.right(), emit);
}

namespace {

// Replays a subroutine body to find the values it can leave in its own
// variables (locals, arguments, return value). It follows declarations,
// assignments to whole variables, if and case (a condition the call's
// constant arguments fix takes one branch), and a final return. A local
// holding a plain copy stands for what it copies. A variable written any
// other way (in a loop, partly, as a call's output) holds an unknown value.
class BodyReplay {
public:
    BodyReplay(const slang::ast::SubroutineSymbol& sub, Bindings bindings)
        : sub_(sub), bindings_(std::move(bindings)) {}

    // The call's constant input arguments a branch decision reads and the
    // body does not write.
    static Bindings fixed(const slang::ast::SubroutineSymbol& sub, const slang::ast::CallExpression& call) {
        BodySummary uncached;
        const auto& summary = summaryOf(sub, uncached);
        if (summary.tested.empty())
            return {};
        auto bindings = bindArguments(call, sub, {}, sub);
        std::erase_if(bindings, [&](const auto& binding) {
            return std::ranges::find(summary.written, binding.first) != summary.written.end() ||
                   std::ranges::find(summary.tested, binding.first) == summary.tested.end();
        });
        return bindings;
    }

    // nullopt for a body it cannot follow: a return inside a branch or a
    // loop, more than kMaxWrites values for one variable.
    std::optional<BodyState> run() {
        if (follow(sub_.getBody()) == Flow::Fail || failed_)
            return std::nullopt;
        return std::move(state_);
    }

private:
    enum class Flow { Next, Returned, Fail };
    static constexpr size_t kMaxWrites = 64;

    void assign(const slang::ast::ValueSymbol& symbol, const slang::ast::Expression& value) {
        const auto* ref = value.unwrapImplicitConversions().as_if<slang::ast::NamedValueExpression>();
        const auto held = ref ? state_.find(&ref->symbol) : state_.end();
        std::vector<BodyWrite> writes = held != state_.end() ? held->second : std::vector<BodyWrite>{{&value, {}}};
        state_[&symbol] = std::move(writes);
    }

    bool writes(const slang::ast::ValueSymbol& symbol) const {
        BodySummary uncached;
        const auto& written = summaryOf(sub_, uncached).written;
        return std::ranges::find(written, &symbol) != written.end();
    }

    // After branches that each started from `prior`, a variable any of them
    // changed can hold any of their values, each also depending on `guards`.
    void merge(const BodyState& prior, const std::vector<BodyState>& branches,
               const std::vector<const slang::ast::Expression*>& guards) {
        state_ = prior;
        std::unordered_set<const slang::ast::ValueSymbol*> symbols;
        for (const auto& branch : branches)
            for (const auto& [symbol, writes] : branch)
                symbols.insert(symbol);
        for (const auto* symbol : symbols) {
            const auto before = prior.find(symbol);
            const bool changed = std::ranges::any_of(branches, [&](const BodyState& branch) {
                const auto after = branch.find(symbol);
                return (after == branch.end()) != (before == prior.end()) ||
                       (after != branch.end() && after->second != before->second);
            });
            if (!changed)
                continue;
            std::vector<BodyWrite> merged;
            const auto* formal = symbol->as_if<slang::ast::FormalArgumentSymbol>();
            for (const auto& branch : branches) {
                const auto after = branch.find(symbol);
                // A branch that leaves an argument alone keeps the call's value: not followed.
                if (after == branch.end() && formal && formal->direction != slang::ast::ArgumentDirection::Out)
                    merged.push_back({nullptr, guards});
                if (after == branch.end())
                    continue;
                for (auto write : after->second) {
                    write.guards.insert(write.guards.end(), guards.begin(), guards.end());
                    if (std::find(merged.begin(), merged.end(), write) == merged.end())
                        merged.push_back(std::move(write));
                }
            }
            failed_ |= merged.size() > kMaxWrites;
            state_[symbol] = std::move(merged);
        }
    }

    // The body's own variables `stmt` writes hold unknown values after it.
    Flow unknown(const slang::ast::Statement& stmt) {
        bool returns = false;
        stmt.visit(slang::ast::makeVisitor([&](auto&, const slang::ast::ReturnStatement&) { returns = true; }));
        if (returns)
            return Flow::Fail;
        BodySummarizer writes;
        stmt.visit(writes);
        for (const auto* symbol : writes.summary.written)
            if (declaredIn(*symbol, sub_))
                state_[symbol] = {{nullptr, {}}};
        return Flow::Next;
    }

    Flow branches(const std::vector<const slang::ast::Statement*>& arms,
                  const std::vector<const slang::ast::Expression*>& guards) {
        const auto prior = state_;
        std::vector<BodyState> results;
        for (const auto* arm : arms) {
            state_ = prior;
            if (arm && follow(*arm) != Flow::Next)
                return Flow::Fail;
            results.push_back(std::move(state_));
        }
        merge(prior, results, guards);
        return Flow::Next;
    }

    Flow follow(const slang::ast::Statement& stmt) {
        using namespace slang::ast;
        switch (stmt.kind) {
        case StatementKind::Empty:
            return Flow::Next;
        case StatementKind::Block:
            return follow(stmt.as<BlockStatement>().body);
        case StatementKind::List:
            for (const auto* item : stmt.as<StatementList>().list)
                if (const auto flow = item ? follow(*item) : Flow::Next; flow != Flow::Next)
                    return flow;
            return Flow::Next;
        case StatementKind::VariableDeclaration: {
            const auto& symbol = stmt.as<VariableDeclStatement>().symbol;
            // A static variable that the body writes keeps the last value instead.
            const bool kept = symbol.lifetime == VariableLifetime::Static && writes(symbol);
            if (const auto* init = symbol.getInitializer(); init && !kept)
                assign(symbol, *init);
            return Flow::Next;
        }
        case StatementKind::Return: {
            const auto& ret = stmt.as<ReturnStatement>();
            if (ret.expr && sub_.returnValVar)
                assign(*sub_.returnValVar, *ret.expr);
            return Flow::Returned;
        }
        case StatementKind::ExpressionStatement: {
            const auto& expr = stmt.as<ExpressionStatement>().expr;
            if (const auto* write = expr.as_if<AssignmentExpression>()) {
                std::vector<const Expression*> indices;
                const auto* to = BodySummarizer::chainBase(write->left(), indices).as_if<NamedValueExpression>();
                // A write to a module signal leaves the body's own variables alone.
                if (targetList(write->left()).parts.empty() && (!to || !declaredIn(to->symbol, sub_)))
                    return Flow::Next;
                if (write->isCompound() || write->timingControl || !to || &write->left() != to)
                    return unknown(stmt);
                assign(to->symbol, write->right());
                return Flow::Next;
            }
            if (const auto* call = expr.as_if<CallExpression>()) {
                const auto* callee = call->isSystemCall() ? nullptr : std::get<0>(call->subroutine);
                if (callee)
                    for (const auto* formal : callee->getArguments())
                        if (formal->direction != ArgumentDirection::In)
                            return unknown(stmt);
                return Flow::Next;
            }
            return unknown(stmt);
        }
        case StatementKind::Conditional: {
            const auto& cond = stmt.as<ConditionalStatement>();
            if (cond.conditions.size() != 1 || cond.conditions.front().pattern)
                return unknown(stmt);
            const auto& condition = *cond.conditions.front().expr;
            if (const auto value = constantValue(condition, bindings_, sub_);
                value && (value->isTrue() || value->isFalse())) {
                if (value->isTrue())
                    return follow(cond.ifTrue);
                return cond.ifFalse ? follow(*cond.ifFalse) : Flow::Next;
            }
            return branches({&cond.ifTrue, cond.ifFalse}, {&condition});
        }
        case StatementKind::Case: {
            const auto& cs = stmt.as<CaseStatement>();
            EvalContext context(ASTContext(sub_, LookupLocation::max));
            context.pushEmptyFrame();
            for (const auto& [formal, value] : bindings_)
                context.createLocal(formal, value);
            if (const auto [taken, known] = cs.getKnownBranch(context); known)
                return taken ? follow(*taken) : Flow::Next;
            std::vector<const Expression*> guards{&cs.expr};
            std::vector<const Statement*> arms;
            for (const auto& item : cs.items) {
                for (const auto* value : item.expressions)
                    if (value && !value->getConstant())
                        guards.push_back(value);
                arms.push_back(item.stmt);
            }
            // With no default, no item may match and the old values stay.
            arms.push_back(cs.defaultCase);
            return branches(arms, guards);
        }
        default:
            return unknown(stmt);
        }
    }

    const slang::ast::SubroutineSymbol& sub_;
    Bindings bindings_;
    BodyState state_;
    bool failed_ = false;
};

// The replay of `sub` for `call` (or on its own), kept per call (per
// subroutine) while a SubroutineReadsCache is alive.
const std::optional<BodyState>& replayed(const slang::ast::SubroutineSymbol& sub,
                                         const slang::ast::CallExpression* call, std::optional<BodyState>& uncached) {
    auto bindings = call ? BodyReplay::fixed(sub, *call) : Bindings{};
    if (!g_subroutine_cache) {
        uncached = BodyReplay(sub, std::move(bindings)).run();
        return uncached;
    }
    // Calls fixing the same conditions replay alike; with none fixed, as the
    // subroutine on its own.
    auto fill = [&](auto& map, auto key) -> const std::optional<BodyState>& {
        auto [it, fresh] = map.try_emplace(std::move(key));
        if (fresh)
            it->second = BodyReplay(sub, std::move(bindings)).run();
        return it->second;
    };
    if (bindings.empty())
        return fill(g_subroutine_cache->results, &sub);
    std::string key = std::to_string(reinterpret_cast<uintptr_t>(&sub));
    for (const auto& [formal, value] : bindings)
        key += '|' + std::to_string(reinterpret_cast<uintptr_t>(formal)) + '=' + value.toString();
    return fill(g_subroutine_cache->replays, std::move(key));
}

// A task selects in the formal's index space. When its input is a
// concatenation, a selected operand can be a direct FF copy on its own.
const slang::ast::NamedValueExpression* packedTaskBase(const slang::ast::Expression& select) {
    using namespace slang::ast;
    const auto* bit = select.as_if<ElementSelectExpression>();
    const auto* slice = select.as_if<RangeSelectExpression>();
    if (!bit && !slice)
        return nullptr;
    const auto* base = (bit ? bit->value() : slice->value()).as_if<NamedValueExpression>();
    return base && base->type->isSimpleBitVector() && constantBitSpan(select) ? base : nullptr;
}

const slang::ast::Expression* selectedOperand(const slang::ast::Expression& select,
                                              const slang::ast::Expression& actual) {
    using namespace slang::ast;
    const auto* concat = actual.as_if<ConcatenationExpression>();
    const auto span = constantBitSpan(select);
    if (!concat || !span || !actual.type->isIntegral() || actual.type->getBitWidth() != span->total)
        return nullptr;
    int64_t offset = span->total;
    const Expression* part = nullptr;
    for (const auto* item : concat->operands()) {
        // Do not discard side effects on the other operands.
        if (!item || (!item->getConstant() && !isPlainCopy(*item)))
            return nullptr;
        offset -= item->type->getBitWidth();
        if (offset == span->lsb && item->type->isEquivalent(*select.type))
            part = item;
    }
    return part;
}

const slang::ast::SubroutineSymbol* localRoutine(const slang::ast::CallExpression& call) {
    using namespace slang::ast;
    const auto* sub = moduleCallee(call);
    if (!sub || call.thisClass() || (sub->flags & ~MethodFlags::Static))
        return nullptr;
    // A hierarchical call would bind the callee's register in the caller's instance.
    const auto* invocation = call.syntax ? call.syntax->as_if<slang::syntax::InvocationExpressionSyntax>() : nullptr;
    const auto* name = invocation ? invocation->left.get() : call.syntax;
    return name && name->kind == slang::syntax::SyntaxKind::IdentifierName ? sub : nullptr;
}

// A task or a void function. Both run in the caller's process.
const slang::ast::SubroutineSymbol* localTask(const slang::ast::CallExpression& call) {
    const auto* sub = localRoutine(call);
    return sub && sub->getReturnType().isVoid() ? sub : nullptr;
}

const slang::ast::SubroutineSymbol* localFunction(const slang::ast::CallExpression& call) {
    const auto* sub = localRoutine(call);
    return sub && !sub->getReturnType().isVoid() ? sub : nullptr;
}

const slang::ast::SubroutineSymbol* localAutomaticTask(const slang::ast::CallExpression& call) {
    const auto* sub = localTask(call);
    return sub && sub->defaultLifetime == slang::ast::VariableLifetime::Automatic ? sub : nullptr;
}

// The routine that a register write runs: a call of its own, or the value of
// a destination. A static function there keeps the plain argument reads.
const slang::ast::SubroutineSymbol* writingRoutine(const slang::ast::CallExpression& call, bool destination) {
    if (!destination)
        return localTask(call);
    const auto* sub = localFunction(call);
    return sub && sub->defaultLifetime == slang::ast::VariableLifetime::Automatic ? sub : nullptr;
}

// The output actual is an lvalue assignment in slang. Do not skip a
// conversion or a side effect on either side of the call boundary.
const slang::ast::NamedValueExpression* taskArgument(const slang::ast::FormalArgumentSymbol& formal,
                                                     const slang::ast::Expression* actual) {
    using namespace slang::ast;
    if (formal.direction == ArgumentDirection::Out) {
        const auto* output = actual ? actual->as_if<AssignmentExpression>() : nullptr;
        actual = output && output->isLValueArg() ? &output->left() : nullptr;
    } else if (formal.direction != ArgumentDirection::In) {
        return nullptr;
    }
    const auto* name = actual ? actual->as_if<NamedValueExpression>() : nullptr;
    return name && name->type->isSimpleBitVector() && name->type->isEquivalent(formal.getType()) ? name : nullptr;
}

// Recognize only a wrapper whose entire body calls a one-input,
// one-output blocking copy. Check actuals here, outside the shared body
// replay, since another invocation may alias the output or have effects.
const slang::ast::Expression* nestedTaskCopy(const slang::ast::CallExpression& call, size_t output) {
    using namespace slang::ast;
    const auto* outer = localAutomaticTask(call);
    const auto* stmt = outer ? outer->getBody().as_if<ExpressionStatement>() : nullptr;
    const auto* nested = stmt ? stmt->expr.as_if<CallExpression>() : nullptr;
    const auto* inner = nested ? localAutomaticTask(*nested) : nullptr;
    if (!inner || inner->getArguments().size() != 2 || nested->arguments().size() != 2)
        return nullptr;
    const auto ports = inner->getArguments();
    const size_t src = ports[0]->direction == ArgumentDirection::In ? 0 : 1;
    const size_t dst = 1 - src;
    const auto* body = inner->getBody().as_if<ExpressionStatement>();
    const auto* copy = body ? body->expr.as_if<AssignmentExpression>() : nullptr;
    if (ports[src]->direction != ArgumentDirection::In || ports[dst]->direction != ArgumentDirection::Out || !copy ||
        copy->isNonBlocking() || copy->isCompound() || copy->timingControl || namedSignal(copy->left()) != ports[dst] ||
        namedSignal(copy->right()) != ports[src] || !ports[src]->getType().isEquivalent(ports[dst]->getType()))
        return nullptr;

    const auto* from = taskArgument(*ports[src], nested->arguments()[src]);
    const auto* to = taskArgument(*ports[dst], nested->arguments()[dst]);
    const auto formals = outer->getArguments();
    if (!from || !to || formals.size() != call.arguments().size() || output >= formals.size() ||
        &to->symbol != formals[output] || formals[output]->direction != ArgumentDirection::Out)
        return nullptr;
    std::unordered_set<const ValueSymbol*> seen;
    const Expression* value = nullptr;
    for (size_t i = 0; i < formals.size(); ++i) {
        const auto* actual = taskArgument(*formals[i], call.arguments()[i]);
        if (!actual || !seen.insert(&actual->symbol).second)
            return nullptr;
        if (i == output)
            continue;
        if (formals[i]->direction != ArgumentDirection::In)
            return nullptr;
        if (&from->symbol == formals[i])
            value = actual;
    }
    return value;
}

// The values a call's body leaves in its outputs, in the caller's terms.
class CallOutputs {
public:
    explicit CallOutputs(const slang::ast::CallExpression& call)
        : call_(call), sub_(call.isSystemCall() ? nullptr : std::get<0>(call.subroutine)) {
        if (!sub_)
            return;
        state_ = &replayed(*sub_, &call, uncached_);
        written_ = &summaryOf(*sub_, summary_).written;
    }

    struct Value {
        const slang::ast::Expression* value;
        std::vector<const slang::ast::Expression*> guards;
    };

    // Each value the body can leave in argument `i`, with the conditions it
    // depends on; nullopt when the output takes the whole call.
    std::optional<std::vector<Value>> values(size_t i) const {
        const auto* writes = writesOf(i);
        if (!writes)
            return std::nullopt;
        std::vector<Value> values;
        for (const auto& write : *writes) {
            const auto* value = write.value ? caller(*write.value, formal(i)) : nestedTaskCopy(call_, i);
            if (!value)
                return std::nullopt;
            std::vector<const slang::ast::Expression*> guards;
            for (const auto* guard : write.guards) {
                const auto* mapped = caller(*guard, nullptr);
                if (!mapped)
                    return std::nullopt;
                if (!mapped->getConstant())
                    guards.push_back(mapped);
            }
            // Branches copying the same argument give one value.
            if (std::ranges::none_of(values,
                                     [&](const Value& seen) { return seen.value == value && seen.guards == guards; }))
                values.push_back({value, std::move(guards)});
        }
        return values;
    }

    // The input arguments an output taking the whole call can read: those
    // its values and conditions name; nullopt for all of them.
    std::optional<std::vector<const slang::ast::FormalArgumentSymbol*>> inputs(size_t i) const {
        const auto* writes = writesOf(i);
        if (!writes)
            return std::nullopt;
        std::vector<const slang::ast::FormalArgumentSymbol*> inputs;
        bool other = false;
        auto visit = [&](const slang::ast::Expression& expr) {
            expr.visit(slang::ast::makeVisitor([&](auto&, const slang::ast::NamedValueExpression& ref) {
                const auto* input = this->input(ref.symbol);
                if (input && std::find(inputs.begin(), inputs.end(), input) == inputs.end())
                    inputs.push_back(input);
                other |= !input && own(ref.symbol);
            }));
        };
        for (const auto& write : *writes) {
            if (!write.value)
                return std::nullopt;
            visit(*write.value);
            for (const auto* guard : write.guards)
                visit(*guard);
        }
        if (other)
            return std::nullopt;
        return inputs;
    }

    // The module signals an output taking the whole call can read: those its
    // values and conditions name; nullopt for all the body reads, when they
    // call a subroutine.
    std::optional<std::vector<const slang::ast::Symbol*>> signals(size_t i) const {
        const auto* writes = writesOf(i);
        if (!writes)
            return std::nullopt;
        std::vector<const slang::ast::Symbol*> signals;
        bool calls = false;
        auto add = [&](const slang::ast::Symbol& symbol) {
            if (!input(symbol) && std::find(signals.begin(), signals.end(), &symbol) == signals.end())
                signals.push_back(&symbol);
        };
        auto visit = [&](const slang::ast::Expression& expr) {
            expr.visit(slang::ast::makeVisitor(
                [&](auto&, const slang::ast::NamedValueExpression& ref) { add(ref.symbol); },
                [&](auto&, const slang::ast::HierarchicalValueExpression& ref) { add(ref.symbol); },
                [&](auto& visitor, const slang::ast::CallExpression& call) {
                    calls |= !call.isSystemCall();
                    visitor.visitDefault(call);
                }));
        };
        for (const auto& write : *writes) {
            if (!write.value)
                return std::nullopt;
            visit(*write.value);
            for (const auto* guard : write.guards)
                visit(*guard);
        }
        if (calls)
            return std::nullopt;
        return signals;
    }

    const slang::ast::FormalArgumentSymbol* formal(size_t i) const {
        const auto formals = sub_ ? sub_->getArguments() : slang::ast::SubroutineSymbol::ArgList{};
        return i < formals.size() ? formals[i] : nullptr;
    }

private:
    const std::vector<BodyWrite>* writesOf(size_t i) const {
        if (!state_ || !*state_ || !formal(i))
            return nullptr;
        const auto it = (*state_)->find(formal(i));
        return it == (*state_)->end() || it->second.empty() ? nullptr : &it->second;
    }

    // An input argument that holds the call's value throughout the body.
    const slang::ast::FormalArgumentSymbol* input(const slang::ast::Symbol& symbol) const {
        const auto* formal = symbol.as_if<slang::ast::FormalArgumentSymbol>();
        const auto formals = sub_->getArguments();
        if (!formal || formal->direction != slang::ast::ArgumentDirection::In || (*state_)->contains(formal) ||
            std::find(formals.begin(), formals.end(), formal) == formals.end())
            return nullptr;
        return formal;
    }

    // The body's own variables, and module variables the body writes: their
    // value at a read is not the caller's.
    bool own(const slang::ast::Symbol& symbol) const {
        return declaredIn(symbol, *sub_) || std::find(written_->begin(), written_->end(), &symbol) != written_->end();
    }

    // A body value in the caller's terms: a constant, the actual of an input
    // argument, or a value that reads only module signals the body does not
    // write. nullptr otherwise.
    const slang::ast::Expression* caller(const slang::ast::Expression& expr,
                                         const slang::ast::FormalArgumentSymbol* output) const {
        if (expr.getConstant())
            return &expr;
        if (const auto* base = packedTaskBase(expr);
            base && sub_->getReturnType().isVoid() && input(base->symbol) &&
            (!output || expr.type->getBitWidth() <= output->getType().getBitWidth())) {
            if (const auto* actual = caller(*base, nullptr))
                return selectedOperand(expr, *actual);
        }
        if (const auto* ref = expr.unwrapImplicitConversions().as_if<slang::ast::NamedValueExpression>();
            ref && ref->symbol.as_if<slang::ast::FormalArgumentSymbol>()) {
            const auto* input = this->input(ref->symbol);
            const auto formals = sub_->getArguments();
            const auto j = size_t(std::find(formals.begin(), formals.end(), input) - formals.begin());
            const bool fits = !output || (input && input->getType().getBitWidth() <= output->getType().getBitWidth());
            return input && fits && j < call_.arguments().size() ? call_.arguments()[j] : nullptr;
        }
        bool reads = false;
        expr.visit(slang::ast::makeVisitor(
            [&](auto&, const slang::ast::NamedValueExpression& ref) { reads |= own(ref.symbol); }));
        return reads ? nullptr : &expr;
    }

    const slang::ast::CallExpression& call_;
    const slang::ast::SubroutineSymbol* sub_;
    std::optional<BodyState> uncached_;
    const std::optional<BodyState>* state_ = nullptr;
    BodySummary summary_;
    const std::vector<const slang::ast::ValueSymbol*>* written_ = nullptr;
};

} // namespace

const slang::ast::Expression* subroutineResult(const slang::ast::SubroutineSymbol& sub,
                                               const slang::ast::ValueSymbol& target) {
    std::optional<BodyState> uncached;
    const auto& state = replayed(sub, nullptr, uncached);
    const auto writes = state ? state->find(&target) : BodyState::const_iterator{};
    if (!state || writes == state->end() || writes->second.size() != 1 || !writes->second.front().guards.empty())
        return nullptr;
    return writes->second.front().value; // nullptr when unknown
}

bool TaskOutputReads::keeps(const slang::ast::Expression& read) const {
    if (!signals)
        return true;
    std::vector<const slang::ast::Expression*> indices;
    const auto& base = BodySummarizer::chainBase(read, indices);
    const auto* symbol = base.kind == slang::ast::ExpressionKind::NamedValue
                             ? &base.as<slang::ast::NamedValueExpression>().symbol
                         : base.kind == slang::ast::ExpressionKind::HierarchicalValue
                             ? &base.as<slang::ast::HierarchicalValueExpression>().symbol
                             : nullptr;
    return !symbol || std::find(signals->begin(), signals->end(), symbol) != signals->end();
}

CallOutputScope::CallOutputScope(const slang::ast::AssignmentExpression* output) : saved_(g_call_output) {
    g_call_output = output;
}
CallOutputScope::~CallOutputScope() {
    g_call_output = saved_;
}

std::optional<TaskOutputReads> taskOutputReads(const slang::ast::CallExpression& call) {
    using namespace slang::ast;
    const auto* sub = call.isSystemCall() ? nullptr : std::get<0>(call.subroutine);
    if (!sub || !sub->getReturnType().isVoid())
        return std::nullopt;
    const auto actuals = call.arguments();
    const auto scoped = g_call_output ? std::find(actuals.begin(), actuals.end(), g_call_output) : actuals.end();
    const void* key = scoped != actuals.end() ? static_cast<const void*>(g_call_output) : &call;
    if (g_subroutine_cache)
        if (const auto it = g_subroutine_cache->task_reads.find(key); it != g_subroutine_cache->task_reads.end())
            return it->second;
    const CallOutputs outputs(call);
    const auto formals = sub->getArguments();
    std::optional<TaskOutputReads> reads;
    bool allSignals = false;
    for (size_t i = 0; i < actuals.size(); ++i) {
        const auto* output = actuals[i] ? actuals[i]->as_if<AssignmentExpression>() : nullptr;
        if (!output || !output->isLValueArg() || (scoped != actuals.end() && output != g_call_output) ||
            outputs.values(i))
            continue;
        const auto inputs = outputs.inputs(i);
        if (!inputs) {
            reads.reset();
            break;
        }
        if (!reads)
            reads.emplace().signals.emplace();
        for (const auto* input : *inputs) {
            const auto j = size_t(std::find(formals.begin(), formals.end(), input) - formals.begin());
            if (j < actuals.size() && std::ranges::find(reads->arguments, actuals[j]) == reads->arguments.end())
                reads->arguments.push_back(actuals[j]);
        }
        const auto signals = outputs.signals(i);
        allSignals |= !signals;
        for (const auto* signal : signals ? *signals : std::vector<const Symbol*>{})
            if (std::ranges::find(*reads->signals, signal) == reads->signals->end())
                reads->signals->push_back(signal);
    }
    if (reads && allSignals)
        reads->signals.reset();
    if (g_subroutine_cache)
        g_subroutine_cache->task_reads.emplace(key, reads);
    return reads;
}

void splitCallOutputs(
    const slang::ast::CallExpression& call,
    const std::function<void(const slang::ast::AssignmentExpression& output, std::string, std::vector<std::string>,
                             const slang::ast::Expression& target, const slang::ast::Expression& value,
                             std::span<const slang::ast::Expression* const> guards)>& emit) {
    using namespace slang::ast;
    const CallOutputs outputs(call);
    const auto actuals = call.arguments();
    for (size_t i = 0; i < actuals.size(); ++i) {
        const auto* output = actuals[i] ? actuals[i]->as_if<AssignmentExpression>() : nullptr;
        if (!output || !output->isLValueArg())
            continue;
        // Each value the body can leave in this output, with what decides
        // it; the whole call when the body's values cannot be followed.
        auto values = outputs.values(i);
        if (!values)
            values.emplace(1, CallOutputs::Value{&call, {}});
        const CallOutputScope scope(output);
        for (const auto& [value, guards] : *values)
            splitConcatPair(output->left(), *value,
                            [&](std::string lhs_name, std::vector<std::string> rhs_signals, const Expression& target,
                                const Expression*) {
                                emit(*output, std::move(lhs_name), std::move(rhs_signals), target, *value, guards);
                            });
    }
}

void splitAssignmentByLHS(
    const slang::ast::AssignmentExpression& assign,
    const std::function<void(std::string, std::vector<std::string>)>& emit)
{
    splitAssignmentTargets(
        assign, [&emit](std::string lhs_name, std::vector<std::string> rhs_signals, const slang::ast::Expression&,
                        const slang::ast::Expression*) { emit(std::move(lhs_name), std::move(rhs_signals)); });
}

// The value of an index expression: its folded constant, or with `eval`
// its value there (a bound loop variable counts).
static slang::ConstantValue indexValue(const slang::ast::Expression& index, slang::ast::EvalContext* eval) {
    if (eval)
        return index.eval(*eval);
    const auto* value = index.getConstant();
    return value ? *value : slang::ConstantValue();
}

bool isPlainCopy(const slang::ast::Expression& expr, slang::ast::EvalContext* eval) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
        return true;
    case EK::MemberAccess:
        return isPlainCopy(expr.as<slang::ast::MemberAccessExpression>().value(), eval);
    case EK::ElementSelect: {
        const auto& select = expr.as<slang::ast::ElementSelectExpression>();
        return indexValue(select.selector(), eval) && isPlainCopy(select.value(), eval);
    }
    case EK::Conversion: {
        const auto& conversion = expr.as<slang::ast::ConversionExpression>();
        return expr.type && conversion.operand().type &&
               expr.type->getBitWidth() == conversion.operand().type->getBitWidth() &&
               isPlainCopy(conversion.operand(), eval);
    }
    default:
        return false;
    }
}

std::optional<BitSpan> constantBitSpan(const slang::ast::Expression& expr, slang::ast::EvalContext* eval) {
    using EK = slang::ast::ExpressionKind;
    auto constantIndex = [eval](const slang::ast::Expression& index) -> std::optional<int32_t> {
        const auto value = indexValue(index, eval);
        if (!value.isInteger())
            return std::nullopt;
        return value.integer().as<int32_t>();
    };
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess: {
        if (!isPlainCopy(expr, eval) || !expr.type || !expr.type->isIntegral())
            return std::nullopt;
        const int64_t width = expr.type->getBitWidth();
        return BitSpan{0, width, width};
    }
    case EK::ElementSelect:
    case EK::RangeSelect: {
        const auto& value = expr.kind == EK::ElementSelect ? expr.as<slang::ast::ElementSelectExpression>().value()
                                                           : expr.as<slang::ast::RangeSelectExpression>().value();
        const auto outer = constantBitSpan(value, eval);
        if (!outer || !value.type || !value.type->hasFixedRange())
            return std::nullopt;
        const auto range = value.type->getFixedRange();
        const int64_t elementWidth = outer->width / static_cast<int64_t>(range.width());
        if (elementWidth <= 0)
            return std::nullopt;
        std::optional<int32_t> left;
        std::optional<int32_t> right;
        if (expr.kind == EK::ElementSelect) {
            left = right = constantIndex(expr.as<slang::ast::ElementSelectExpression>().selector());
        } else {
            const auto& select = expr.as<slang::ast::RangeSelectExpression>();
            if (select.getSelectionKind() != slang::ast::RangeSelectionKind::Simple)
                return std::nullopt;
            left = constantIndex(select.left());
            right = constantIndex(select.right());
        }
        if (!left || !right || !range.containsPoint(*left) || !range.containsPoint(*right))
            return std::nullopt;
        const int64_t low = std::min(range.translateIndex(*left), range.translateIndex(*right));
        const int64_t count = std::abs(static_cast<int64_t>(*left) - *right) + 1;
        return BitSpan{outer->lsb + low * elementWidth, count * elementWidth, outer->total};
    }
    default:
        return std::nullopt;
    }
}

bool copiesUnchanged(const slang::ast::Expression& target, const slang::ast::Expression& rhs,
                     slang::ast::EvalContext* eval) {
    using EK = slang::ast::ExpressionKind;
    if (target.kind == EK::NamedValue || target.kind == EK::HierarchicalValue || target.kind == EK::MemberAccess)
        return isPlainCopy(rhs, eval);
    const slang::ast::Expression* source = &rhs;
    while (source->kind == EK::Conversion) {
        const auto& operand = source->as<slang::ast::ConversionExpression>().operand();
        if (!source->type || !operand.type || source->type->getBitWidth() != operand.type->getBitWidth())
            return false;
        source = &operand;
    }
    const auto written = constantBitSpan(target, eval);
    const auto read = constantBitSpan(*source, eval);
    return written && read && *written == *read;
}

// Only adjacent statements in the same list can replace one another
// here. A later write inside a branch or loop may never execute.
static bool replacesWrite(const AssignInfo& first, const AssignInfo& next) {
    using namespace slang::ast;
    // A single statement at the call site can expand to a guarded write.
    // The earlier value still reaches the receiver when the task skips it.
    if (!next.guards.empty() || !next.path.empty() || next.skippable || next.assignment->timingControl ||
        first.assignment->timingControl)
        return false;
    const auto* written = namedSignal(*first.target);
    if (!written || written != namedSignal(*next.target) || next.assignment->isCompound() ||
        first.target != &first.assignment->left() || next.target != &next.assignment->left() ||
        first.assignment->isNonBlocking() != next.assignment->isNonBlocking())
        return false;
    if (next.assignment->isNonBlocking())
        return true;
    bool readsPrior = false;
    next.value->visit(makeVisitor([&](auto& self, const ValueExpressionBase& ref) {
        if (const auto* inside = modportValue(ref))
            inside->visit(self);
        else
            readsPrior |= namedSignal(ref) == writtenVariable(*first.target);
    }));
    return !readsPrior;
}

const slang::ast::Statement* loopBody(const slang::ast::Statement& stmt) {
    using namespace slang::ast;
    switch (stmt.kind) {
    case StatementKind::ForLoop:
        return &stmt.as<ForLoopStatement>().body;
    case StatementKind::ForeachLoop:
        return &stmt.as<ForeachLoopStatement>().body;
    case StatementKind::RepeatLoop:
        return &stmt.as<RepeatLoopStatement>().body;
    case StatementKind::WhileLoop:
        return &stmt.as<WhileLoopStatement>().body;
    case StatementKind::DoWhileLoop:
        return &stmt.as<DoWhileLoopStatement>().body;
    case StatementKind::ForeverLoop:
        return &stmt.as<ForeverLoopStatement>().body;
    default:
        return nullptr;
    }
}

// Include variables read by callees. A covered select no longer depends on prior storage.
static std::unordered_set<const slang::ast::ValueSymbol*>
variablesIn(const BlockRead& read, const std::function<bool(const slang::ast::Expression&)>& covered = {}) {
    using namespace slang::ast;
    std::unordered_set<const ValueSymbol*> found;
    auto select = [&](auto& self, const auto& e) {
        if (!covered || !covered(e))
            self.visitDefault(e);
    };
    auto visitor =
        makeVisitor([&](auto& self, const ElementSelectExpression& e) { select(self, e); },
                    [&](auto& self, const RangeSelectExpression& e) { select(self, e); },
                    [&](auto& self, const MemberAccessExpression& e) { select(self, e); },
                    [&](auto& self, const ValueExpressionBase& e) {
                        if (const auto* inside = modportValue(e))
                            inside->visit(self);
                        else if (e.symbol.kind != SymbolKind::Parameter && e.symbol.kind != SymbolKind::EnumValue)
                            found.insert(namedSignal(e));
                    },
                    [&](auto& self, const AssignmentExpression& assign) { assign.right().visit(self); },
                    [&](auto& self, const CallExpression& call) {
                        for (const auto* argument : callReads(call))
                            if (argument)
                                argument->visit(self);
                        for (const auto* argument : inoutReads(call))
                            argument->visit(self);
                        for (const auto& inner : subroutineReads(call))
                            rootOf(*inner.expr).visit(self);
                    });
    for (const auto* e : read.expressions)
        e->visit(visitor);
    return found;
}

// `s <<= 1` as `s = s << 1`. slang puts a placeholder for the old value into the right side.
static const slang::ast::AssignmentExpression* writtenOut(const slang::ast::AssignmentExpression& assign) {
    using namespace slang::ast;
    Compilation* nodes = nullptr;
    assign.left().visit(makeVisitor(
        [&](auto&, const ValueExpressionBase& e) { nodes = &e.symbol.getParentScope()->getCompilation(); }));
    if (!nodes)
        return &assign;
    // slang takes operands that are not const.
    auto fill = [&](auto& self, const Expression& e) -> Expression& {
        if (const auto* cast = e.as_if<ConversionExpression>())
            return *nodes->emplace<ConversionExpression>(*cast->type, cast->conversionKind, self(self, cast->operand()),
                                                         cast->sourceRange);
        if (const auto* op = e.as_if<BinaryExpression>())
            return *nodes->emplace<BinaryExpression>(op->op, *op->type, self(self, op->left()),
                                                     const_cast<Expression&>(op->right()), op->sourceRange,
                                                     op->opRange);
        return const_cast<Expression&>(e.kind == ExpressionKind::LValueReference ? assign.left() : e);
    };
    return nodes->emplace<AssignmentExpression>(std::nullopt, false, *assign.type,
                                                const_cast<Expression&>(assign.left()), fill(fill, assign.right()),
                                                assign.timingControl, assign.sourceRange);
}

static const slang::ast::AssignmentExpression* assignmentOf(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    if (const auto* assign = expr.as_if<AssignmentExpression>())
        return assign->isCompound() ? writtenOut(*assign) : assign;
    const auto* step = expr.as_if<UnaryExpression>();
    const auto* count = step && OpInfo::isLValue(step->op) ? writtenVariable(step->operand()) : nullptr;
    if (!count)
        return nullptr;
    // slang takes operands that are not const.
    return count->getParentScope()->getCompilation().emplace<AssignmentExpression>(
        BinaryOperator::Add, false, *step->type, const_cast<Expression&>(step->operand()),
        const_cast<Expression&>(expr), nullptr, expr.sourceRange);
}

namespace {

// All consumers of a cached expansion must use the same limits.
struct TaskBudget {
    size_t calls, statements, forwarding, depth, expressions;
};
constexpr TaskBudget normalTasks{8, 128, 128, 8, 16384};
constexpr TaskBudget deepTasks{16, 512, 512, 32, 524288};

const TaskBudget& taskBudget() {
    return g_subroutine_cache && g_subroutine_cache->deepTasks ? deepTasks : normalTasks;
}

struct TaskExpansion {
    std::array<const slang::ast::SubroutineSymbol*, deepTasks.calls> active{};
    size_t remaining = taskBudget().statements;
    size_t forwarding = taskBudget().forwarding;
    // Visitors follow every occurrence of a shared expression. Charge
    // substitutions as well as statements to bound repeated t = t + t.
    size_t expressions = taskBudget().expressions;
    const char* kind = nullptr;
    size_t limit = 0;

    slang::SourceLocation stopped_at;
    slang::SourceLocation visiting; // the statement being expanded
    const slang::ast::ValueSymbol* stopped_signal = nullptr;
    std::vector<const slang::ast::ValueSymbol*> substituted;
    // Written names of a rewritten branch or indexed store. Lanes that it
    // leaves alone repeat this same node, which the RTL never reads.
    std::unordered_set<const slang::ast::NamedValueExpression*> targets;
    slang::ast::EvalContext* iteration = nullptr;
    std::optional<TaskLimit::Context> unresolvedFunction;
    const slang::ast::Expression* opaque = nullptr; // argument kept whole although its function writes signals

    bool functionFailure(const char* cause, slang::SourceLocation location) {
        if (!kind && !unresolvedFunction)
            unresolvedFunction = TaskLimit::Context{cause, location, {}};
        return false;
    }

    std::nullptr_t unknownWrite(slang::SourceLocation site, const slang::ast::ValueSymbol* signal, const char* target) {
        if (!kind && unresolvedFunction)
            unresolvedFunction->target_kind = target;
        return stop("write_value", 0, site, signal);
    }

    std::nullptr_t stop(const char* reason, size_t maximum, slang::SourceLocation site,
                        const slang::ast::ValueSymbol* signal = nullptr) {
        if (!kind) {
            kind = reason;
            limit = maximum;
            stopped_at = site;
            stopped_signal = signal;
        }
        return nullptr;
    }
};

// Within a run of plain nonblocking writes, no value or condition can
// change before the next assignment samples it. Stop at local rebinding,
// unrecognized guards and calls. Bound the scan even for an oversized task.
std::vector<bool> redundantTaskWrites(const slang::ast::StatementList& list) {
    using namespace slang::ast;
    if (list.list.size() < 2 || list.list.size() > taskBudget().statements)
        return {};
    const auto signal = [](const Expression& expr) -> const ValueSymbol* {
        const auto* ref = expr.as_if<NamedValueExpression>();
        if (!ref || !ref->type->isSimpleBitVector())
            return nullptr;
        return ref->symbol.kind == SymbolKind::FormalArgument || instanceSignal(ref->symbol) ? &ref->symbol : nullptr;
    };
    struct Guard {
        const ValueSymbol* lhs = nullptr;
        const ValueSymbol* rhs = nullptr;
        std::optional<UnaryOperator> unary;
        std::optional<BinaryOperator> binary;
        bool operator==(const Guard&) const = default;
        explicit operator bool() const { return lhs; }
    };
    // One operator on unchanged simple signals. Include both operands in
    // source order and exclude conversions, side effects and local values.
    const auto guardOf = [&](const Expression& e) -> Guard {
        if (const auto* op = e.as_if<UnaryExpression>()) {
            if (op->op == UnaryOperator::BitwiseNot || op->op == UnaryOperator::LogicalNot)
                return {.lhs = signal(op->operand()), .unary = op->op};
        }
        if (const auto* op = e.as_if<BinaryExpression>()) {
            if (op->op == BinaryOperator::BinaryAnd || op->op == BinaryOperator::BinaryOr ||
                op->op == BinaryOperator::BinaryXor)
                if (const auto* rhs = signal(op->right()))
                    return {.lhs = signal(op->left()), .rhs = rhs, .binary = op->op};
        }
        return {.lhs = signal(e)};
    };
    struct Write {
        const ValueSymbol* target;
        Guard guard;
        const ValueSymbol* data;
    };
    std::vector<Write> writes;
    for (const auto* stmt : list.list) {
        Guard guard;
        if (const auto* cond = stmt->as_if<ConditionalStatement>()) {
            if (cond->ifFalse || cond->check != UniquePriorityCheck::None || cond->conditions.size() != 1 ||
                cond->conditions[0].pattern || !(guard = guardOf(*cond->conditions[0].expr))) {
                writes.push_back({});
                continue;
            }
            stmt = &cond->ifTrue;
        }
        const auto* effect = stmt->as_if<ExpressionStatement>();
        const auto* nba = effect ? effect->expr.as_if<AssignmentExpression>() : nullptr;
        if (nba && nba->isNonBlocking() && !nba->isCompound() && !nba->timingControl) {
            const auto* target = signal(nba->left());
            const auto* data = signal(nba->right());
            if (target && instanceSignal(*target) && data) {
                writes.push_back({target, guard, data});
                continue;
            }
        }
        writes.push_back({});
    }
    std::vector<bool> skip(writes.size());
    for (size_t i = 0; i < writes.size(); ++i) {
        const auto& w = writes[i];
        if (!w.target)
            continue;
        // A later write under the same condition wins even for an X or Z
        // guard because neither branch is taken in that case.
        for (size_t j = i + 1; j < writes.size() && writes[j].target; ++j)
            if (writes[j].target == w.target && (!writes[j].guard || writes[j].guard == w.guard)) {
                skip[i] = true;
                break;
            }
        // After discarding shadowed writes the selected value may already
        // be the default. Such a guard has no control role at the receiver.
        if (w.guard && !skip[i])
            for (size_t j = i; j > 0 && writes[j - 1].target; --j) {
                const auto& prev = writes[j - 1];
                if (prev.target == w.target && !skip[j - 1]) {
                    skip[i] = !prev.guard && prev.data == w.data;
                    break;
                }
            }
    }
    return skip;
}

// Check after binding: two different inputs may be copies of the same FF.
// Keep compound expressions and nested muxes, whose pins can arrive separately.
bool sameTaskSignal(const slang::ast::Expression& lhs, const slang::ast::Expression& rhs) {
    const auto* l = lhs.as_if<slang::ast::NamedValueExpression>();
    const auto* r = rhs.as_if<slang::ast::NamedValueExpression>();
    return l && r && &l->symbol == &r->symbol;
}

bool sameTaskCopy(const slang::ast::Statement& a, const slang::ast::Statement& b) {
    using namespace slang::ast;
    const auto copy = [](const Statement& stmt) {
        const auto* effect = stmt.as_if<ExpressionStatement>();
        const auto* write = effect ? effect->expr.as_if<AssignmentExpression>() : nullptr;
        return write && write->isNonBlocking() && !write->timingControl && !write->isCompound() ? write : nullptr;
    };
    const auto* x = copy(a);
    const auto* y = copy(b);
    if (!x || !y || !sameTaskSignal(x->left(), y->left()))
        return false;
    if (sameTaskSignal(x->right(), y->right()))
        return true;
    const auto* l = x->right().unwrapImplicitConversions().as_if<IntegerLiteral>();
    const auto* r = y->right().unwrapImplicitConversions().as_if<IntegerLiteral>();
    return l && r && l->type->isMatching(*r->type) && exactlyEqual(l->getValue(), r->getValue());
}

// Only the structural read uses this mask. RTL execution keeps the
// original case, where a Z in the selector can match disjoint keys.
std::vector<const slang::ast::Expression*> caseSelectors(const slang::ast::CaseStatement& choice) {
    using namespace slang::ast;
    const bool x = choice.condition == CaseStatementCondition::WildcardXOrZ;
    const auto* concat = choice.expr.as_if<ConcatenationExpression>();
    if ((!x && choice.condition != CaseStatementCondition::WildcardJustZ) ||
        choice.check != UniquePriorityCheck::None || !choice.expr.type->isIntegral())
        return {&choice.expr};
    const auto width = choice.expr.type->getBitWidth();
    const auto* base = targetSignal(choice.expr);
    if (!width || width > 4096 || (!concat && (!base || !constantBitSpan(choice.expr))))
        return {&choice.expr};
    std::vector<bool> live(width);
    size_t budget = 65536;
    std::vector<slang::SVInt> later;
    for (const auto& item : std::views::reverse(choice.items)) {
        const bool repeats = choice.defaultCase && sameTaskCopy(*item.stmt, *choice.defaultCase);
        for (const auto* key : item.expressions) {
            const auto* literal = key ? key->unwrapImplicitConversions().as_if<IntegerLiteral>() : nullptr;
            if (!literal || literal->type->getBitWidth() != width || width > budget)
                return {&choice.expr};
            budget -= width;
            auto bits = literal->getValue();
            if (bits.getBitWidth() != width || (bits.hasUnknown() && !key->type->isFourState()))
                return {&choice.expr};
            if (repeats) {
                // An earlier copy of the default matters only if it can
                // suppress a different write under first-match priority.
                bool overlaps = false;
                for (const auto& pattern : later) {
                    if (width > budget)
                        return {&choice.expr};
                    budget -= width;
                    if (!(bits ^ pattern).countOnes()) {
                        overlaps = true;
                        break;
                    }
                }
                if (!overlaps)
                    continue;
            } else {
                later.push_back(bits);
            }
            for (slang::bitwidth_t i = 0; i < width; ++i) {
                const auto bit = bits[i];
                if (!bit.isUnknown() || (!x && bit.value != slang::logic_t::z.value))
                    live[i] = true;
            }
        }
    }
    if (!concat) {
        const auto count = std::ranges::count(live, true);
        if (!count)
            return {};
        if (count == width)
            return {&choice.expr};
        auto& nodes = base->getParentScope()->getCompilation();
        const auto range = choice.expr.sourceRange;
        slang::SVInt mask(width, 0, false);
        const slang::SVInt one(1, 1, false);
        for (slang::bitwidth_t i = 0; i < width; ++i)
            if (live[i])
                mask.set(i, i, one);
        auto* fixed = nodes.emplace<IntegerLiteral>(nodes, *choice.expr.type, mask, false, range);
        return {nodes.emplace<BinaryExpression>(BinaryOperator::BinaryAnd, *choice.expr.type,
                                                const_cast<Expression&>(choice.expr), *fixed, range, range)};
    }
    std::vector<const Expression*> fields;
    auto hi = width;
    for (const auto* field : concat->operands()) {
        if (!field || field->type->getBitWidth() > hi || (!field->getConstant() && !isPlainCopy(*field)))
            return {&choice.expr};
        const auto lo = hi - field->type->getBitWidth();
        if (std::find(live.begin() + lo, live.begin() + hi, true) != live.begin() + hi)
            fields.push_back(field);
        hi = lo;
    }
    return hi || fields.size() == concat->operands().size() ? std::vector{&choice.expr} : fields;
}

const slang::ast::AssignmentExpression* blockingWrite(const slang::ast::Statement& arm) {
    using namespace slang::ast;
    const auto* effect = arm.as_if<ExpressionStatement>();
    const auto* write = effect ? effect->expr.as_if<AssignmentExpression>() : nullptr;
    return write && !write->isNonBlocking() && !write->isCompound() && !write->timingControl ? write : nullptr;
}

// A named block can introduce its own declarations or multiple writes.
// Only remove single-statement sequential wrappers. Charge them when
// the rewrite succeeds, since a fallback walk pays for them itself.
const slang::ast::Statement* singleArm(const slang::ast::Statement* arm, TaskExpansion& expansion, size_t& remaining) {
    using namespace slang::ast;
    while (arm) {
        const Statement* inner;
        if (const auto* block = arm->as_if<BlockStatement>();
            block && block->blockKind == StatementBlockKind::Sequential)
            inner = &block->body;
        else if (const auto* list = arm->as_if<StatementList>(); list && list->list.size() == 1)
            inner = list->list.front();
        else
            return arm;
        if (!remaining)
            return expansion.stop("statements", taskBudget().statements, arm->sourceRange.start());
        --remaining;
        arm = inner;
    }
    return nullptr;
}

bool pureTaskExpression(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    bool safe = true;
    expr.visit(makeVisitor([&](auto&, const AssignmentExpression&) { safe = false; },
                           [&](auto&, const CallExpression&) { safe = false; },
                           [&](auto& v, const UnaryExpression& op) {
                               safe &= !OpInfo::isLValue(op.op);
                               v.visitDefault(op);
                           }));
    return safe;
}

slang::ast::Expression* taskSlice(slang::ast::Compilation& nodes, const slang::ast::SubroutineSymbol& sub,
                                  const slang::ast::NamedValueExpression& base, slang::ast::EvalContext& eval,
                                  int64_t lo, int64_t hi) {
    using namespace slang::ast;
    auto& name = const_cast<NamedValueExpression&>(base);
    const int64_t width = base.type->getBitWidth();
    if (!lo && hi == width)
        return &name;
    const ASTContext context(sub, LookupLocation::max);
    auto& piece = Expression::buildPackedSelectTree(nodes, name, {int32_t(hi - 1), int32_t(lo)}, context);
    // Cache the synthetic constant indices for subsequent task binding.
    if (piece.bad() || constantBitSpan(piece, &eval) != BitSpan{lo, hi - lo, width} || !packedTaskBase(piece))
        return nullptr;
    return &piece;
}

// Lower a dynamic packed-bit store into a guarded update of the
// addressable lanes only. The index is an original RTL index, while
// slice assembly below uses offsets from the right bound.
const slang::ast::AssignmentExpression* indexedFunctionWrite(slang::ast::Compilation& nodes,
                                                             const slang::ast::SubroutineSymbol& sub,
                                                             const slang::ast::AssignmentExpression* write,
                                                             TaskExpansion& expansion) {
    using namespace slang::ast;
    if (!write || sub.getReturnType().isVoid())
        return write;
    auto unresolved = [&](const Expression& index) {
        expansion.functionFailure("indexed_write", index.sourceRange.start());
        return nullptr;
    };
    const auto* bit = write->left().as_if<ElementSelectExpression>();
    if (!bit) {
        const auto* slice = write->left().as_if<RangeSelectExpression>();
        if (slice && !slice->left().getConstant())
            return unresolved(slice->left());
        return write;
    }
    auto& index = const_cast<Expression&>(bit->selector());
    const auto* base = bit->value().as_if<NamedValueExpression>();
    // Shared stores still pass the caller's ordering and alias checks.
    if (!base || (!declaredIn(base->symbol, sub) && !instanceSignal(base->symbol)) ||
        base->symbol.kind != SymbolKind::Variable || !base->type->isSimpleBitVector() || !base->type->hasFixedRange() ||
        bit->type->getBitWidth() != 1)
        return index.getConstant() ? write : unresolved(index);
    // Both arms of a one-bit vector update have the declared storage
    // type. Its bit-select alone would always be unsigned.
    auto assign = [&](Expression& target, Expression& rhs) {
        auto* value = &rhs;
        if (!target.type->isMatching(*rhs.type))
            value =
                nodes.emplace<ConversionExpression>(*target.type, ConversionKind::Implicit, rhs, write->sourceRange);
        return nodes.emplace<AssignmentExpression>(std::nullopt, false, *target.type, target, *value, nullptr,
                                                   write->sourceRange);
    };
    if (index.getConstant()) {
        if (base->type->getBitWidth() == 1 && constantBitSpan(*bit))
            return assign(const_cast<NamedValueExpression&>(*base), const_cast<Expression&>(write->right()));
        return write;
    }
    if (!index.type->isIntegral() || !pureTaskExpression(index) || !pureTaskExpression(write->right()))
        return unresolved(index);
    const auto width = index.type->getBitWidth();
    const bool sign = index.type->isSigned();
    if (width == 0 || width > 64)
        return unresolved(index);
    const auto range = base->type->getFixedRange();
    const auto limit = int64_t{1} << std::min<unsigned>(32, width - unsigned(sign));
    const auto lower = std::max<int64_t>(range.lower(), sign ? -limit : 0);
    const auto upper = std::min<int64_t>(range.upper(), limit - 1);
    expansion.targets.insert(base); // Lanes outside the index keep their value.
    if (lower > upper) {
        // No index encoding selects a bit of this vector. A self assignment
        // marks an empty write for the branch merge below.
        auto& name = const_cast<NamedValueExpression&>(*base);
        return assign(name, name);
    }
    // The binder charges the full expression cost, including substituted
    // arguments. Avoid building a tree that cannot fit even before binding.
    if (uint64_t(upper - lower + 1) > expansion.expressions / 5)
        return expansion.stop("expressions", taskBudget().expressions, index.sourceRange.start());

    const auto lo = range.translateIndex(int32_t(range.isLittleEndian() ? lower : upper));
    const auto hi = lo + (upper - lower + 1);
    const auto span = write->sourceRange;
    EvalContext eval(sub, EvalFlags::CacheResults);
    auto* lhs = taskSlice(nodes, sub, *base, eval, lo, hi);
    if (!lhs)
        return unresolved(index);
    std::vector<Expression*> bits;
    for (auto i = hi; i > lo; --i) {
        auto* old = taskSlice(nodes, sub, *base, eval, i - 1, i);
        if (!old)
            return unresolved(index);
        const auto lane = range.isLittleEndian() ? range.right + (i - 1) : range.right - (i - 1);
        auto* key =
            nodes.emplace<IntegerLiteral>(nodes, *index.type, slang::SVInt(width, uint64_t(lane), sign), false, span);
        // An X or Z address leaves the previous bit intact.
        auto* selected = nodes.emplace<BinaryExpression>(BinaryOperator::CaseEquality, nodes.getBitType(), index, *key,
                                                         index.sourceRange, span);
        const ConditionalExpression::Condition guard{selected};
        bits.push_back(nodes.emplace<ConditionalExpression>(
            *bit->type, nodes.copyFrom<ConditionalExpression::Condition>({&guard, 1}), span.start(),
            const_cast<Expression&>(write->right()), *old, span, false, false));
    }
    Expression* value = bits.front();
    if (bits.size() > 1)
        value = nodes.emplace<ConcatenationExpression>(*lhs->type, nodes.copyFrom<Expression*>(bits), span);
    return assign(*lhs, *value);
}

// Two overlapping writes form one continuous field. Each branch
// preserves only its own uncovered ends. Bits outside the union are
// independent of the branch and stay in the caller's slice overlay.
bool joinOverlappingWrites(slang::ast::Compilation& nodes, const slang::ast::SubroutineSymbol& sub,
                           const slang::ast::NamedValueExpression& base, const slang::ast::AssignmentExpression*& yes,
                           BitSpan a, const slang::ast::AssignmentExpression*& no, BitSpan b) {
    using namespace slang::ast;
    EvalContext eval(sub, EvalFlags::CacheResults);
    auto select = [&](int64_t lo, int64_t hi) { return taskSlice(nodes, sub, base, eval, lo, hi); };
    const auto lo = std::min(a.lsb, b.lsb);
    const auto hi = std::max(a.lsb + a.width, b.lsb + b.width);
    auto* field = select(lo, hi);
    auto widen = [&](const AssignmentExpression*& write, BitSpan part) {
        if (part.lsb == lo && part.width == hi - lo)
            return true;
        std::vector<Expression*> pieces;
        if (part.lsb + part.width < hi)
            pieces.push_back(select(part.lsb + part.width, hi));
        pieces.push_back(const_cast<Expression*>(&write->right()));
        if (lo < part.lsb)
            pieces.push_back(select(lo, part.lsb));
        if (std::ranges::find(pieces, nullptr) != pieces.end())
            return false;
        auto* value = nodes.emplace<ConcatenationExpression>(*field->type, nodes.copyFrom<Expression*>(pieces),
                                                             write->sourceRange);
        write = nodes.emplace<AssignmentExpression>(std::nullopt, false, *field->type, *field, *value, nullptr,
                                                    write->sourceRange);
        return true;
    };
    return field && widen(yes, a) && widen(no, b);
}

struct TaskSlice {
    const slang::ast::NamedValueExpression* base;
    const slang::ast::AssignmentExpression* write;
    BitSpan span;
};

// Only pure blocking assignments may be evaluated independently in both arms.
// Leave NBAs, calls and other effects on the ordinary guarded statement path.
std::vector<TaskSlice> branchSlices(const slang::ast::ConditionalStatement& branch, TaskExpansion& expansion) {
    using namespace slang::ast;
    const auto& control = *branch.conditions.front().expr;
    if (branch.check != UniquePriorityCheck::None || !control.type->isIntegral() || !pureTaskExpression(control))
        return {};
    std::vector<TaskSlice> targets;
    size_t remaining = expansion.remaining;
    auto collect = [&](auto&& self, const Statement& stmt) -> bool {
        if (!remaining) {
            expansion.stop("statements", taskBudget().statements, stmt.sourceRange.start());
            return false;
        }
        --remaining;
        if (const auto* block = stmt.as_if<BlockStatement>())
            return block->blockKind == StatementBlockKind::Sequential && self(self, block->body);
        if (const auto* list = stmt.as_if<StatementList>())
            return std::ranges::all_of(list->list, [&](const auto* item) { return self(self, *item); });
        const auto* write = blockingWrite(stmt);
        if (!write || !pureTaskExpression(write->right()))
            return false;
        const auto* base = write->left().as_if<NamedValueExpression>();
        if (!base)
            base = packedTaskBase(write->left());
        const auto span = constantBitSpan(write->left());
        if (!base || !span || !base->type->isSimpleBitVector())
            return false;
        for (const auto& prev : targets) {
            if (&prev.base->symbol != &base->symbol)
                continue;
            if (prev.span == *span)
                return true;
            if (prev.span.lsb < span->lsb + span->width && span->lsb < prev.span.lsb + prev.span.width)
                return false;
        }
        targets.push_back({base, write, *span});
        return true;
    };
    if (!collect(collect, branch.ifTrue) || (branch.ifFalse && !collect(collect, *branch.ifFalse)))
        return {};
    return targets;
}

// A procedural if with no known one takes the false arm. A four-state
// ternary by itself would merge both values on X or Z.
slang::ast::Expression* taskGuard(slang::ast::Compilation& nodes, const slang::ast::Expression& control,
                                  slang::SourceRange range, slang::ast::Expression* label = nullptr) {
    using namespace slang::ast;
    auto* test = const_cast<Expression*>(&control);
    if (!label) {
        if (test->type->getBitWidth() > 1)
            test = nodes.emplace<UnaryExpression>(UnaryOperator::BitwiseOr, nodes.getLogicType(), *test, range, range);
        label = nodes.emplace<IntegerLiteral>(nodes, nodes.getLogicType(), slang::SVInt(1, 1, false), false, range);
    }
    return nodes.emplace<BinaryExpression>(BinaryOperator::CaseEquality, nodes.getBitType(), *test, *label, range,
                                           range);
}

// Both alternatives use the binding before this blocking update, including
// an implicit else. A sequenced function call can update a shared binding.
const slang::ast::Statement* localChoice(slang::ast::Compilation& nodes, const slang::ast::Statement& stmt,
                                         const slang::ast::SubroutineSymbol& sub, TaskExpansion& expansion,
                                         const auto& initialLocal, const slang::ast::Expression* prior = nullptr,
                                         bool terminal = false, bool allowShared = false,
                                         const slang::ast::AssignmentExpression** otherWrite = nullptr) {
    using namespace slang::ast;
    const auto* branch = stmt.as_if<ConditionalStatement>();
    const auto* match = stmt.as_if<CaseStatement>();
    if (branch) {
        if (branch->check != UniquePriorityCheck::None || branch->conditions.size() != 1 ||
            branch->conditions.front().pattern)
            return nullptr;
    } else if (!match || match->check != UniquePriorityCheck::None ||
               match->condition != CaseStatementCondition::Normal || match->items.empty() || match->items.size() > 2 ||
               match->items.front().expressions.size() != 1)
        return nullptr;
    const bool binary = match && match->items.size() == 2;
    if (binary) {
        if (match->defaultCase || match->items.back().expressions.size() != 1 || match->expr.type->getBitWidth() != 1 ||
            !namedSignal(match->expr))
            return nullptr;
        auto label = [](const Expression* expr) {
            const auto* key = expr ? expr->unwrapImplicitConversions().as_if<IntegerLiteral>() : nullptr;
            if (!key || key->type->getBitWidth() != 1 || key->getValue().hasUnknown())
                return -1;
            return int(key->getValue().countOnes());
        };
        if (label(match->items.front().expressions.front()) + label(match->items.back().expressions.front()) != 1)
            return nullptr;
    }
    size_t remaining = expansion.remaining;
    const auto* first = singleArm(branch ? &branch->ifTrue : &*match->items.front().stmt, expansion, remaining);
    const auto* other = branch ? branch->ifFalse : binary ? &*match->items.back().stmt : match->defaultCase;
    const auto* last = singleArm(other, expansion, remaining);
    auto target = [](const Expression& e) {
        const auto* ref = e.as_if<NamedValueExpression>();
        return ref ? ref : packedTaskBase(e);
    };
    auto armWrite = [&](const Statement* arm) -> const AssignmentExpression* {
        if (!arm)
            return nullptr;
        const auto* ret = arm->as_if<ReturnStatement>();
        if (!ret) {
            const auto* write = blockingWrite(*arm);
            if (write)
                expansion.targets.insert(target(write->left()));
            return indexedFunctionWrite(nodes, sub, write, expansion);
        }
        // A terminal return has the same value as a final assignment to
        // the function result. Earlier returns can skip later effects.
        if (!terminal || !ret->expr || !sub.returnValVar || !sub.returnValVar->getType().isEquivalent(*ret->expr->type))
            return nullptr;
        auto* lhs = nodes.emplace<NamedValueExpression>(*sub.returnValVar, arm->sourceRange);
        return nodes.emplace<AssignmentExpression>(std::nullopt, false, *lhs->type, *lhs,
                                                   const_cast<Expression&>(*ret->expr), nullptr, arm->sourceRange);
    };
    const auto* yes = armWrite(first);
    const auto* no = armWrite(last);
    if (!yes || (other && !no))
        return nullptr;
    auto writable = [&](const NamedValueExpression* lhs) {
        return lhs && lhs->type->isSimpleBitVector() &&
               (declaredIn(lhs->symbol, sub) || (allowShared && instanceSignal(lhs->symbol)));
    };
    const auto* ref = target(yes->left());
    if (!writable(ref))
        return nullptr;
    bool split = false;
    if (no) {
        const auto* alt = target(no->left());
        if (!writable(alt))
            return nullptr;
        const bool distinct = &alt->symbol != &ref->symbol;
        if (distinct && !sub.getReturnType().isVoid())
            return nullptr;
        auto keep = [&](const AssignmentExpression& other) {
            auto& lhs = const_cast<Expression&>(other.left());
            return nodes.emplace<AssignmentExpression>(std::nullopt, false, *lhs.type, lhs, lhs, nullptr,
                                                       stmt.sourceRange);
        };
        // An unreachable indexed arm retains only the opposite arm's
        // selected bits. Untouched lanes must not depend on the branch.
        if (&yes->left() == &yes->right())
            yes = keep(*no);
        else if (&no->left() == &no->right())
            no = keep(*yes);
        const auto a = constantBitSpan(yes->left()), b = constantBitSpan(no->left());
        split = distinct || a != b;
        if (split) {
            if (!otherWrite || prior || !a || !b)
                return nullptr;
            if (!distinct && a->lsb < b->lsb + b->width && b->lsb < a->lsb + a->width) {
                if (!joinOverlappingWrites(nodes, sub, *ref, yes, *a, no, *b))
                    return nullptr;
                split = false;
            }
        } else if (!yes->left().type->isMatching(*no->left().type))
            return nullptr;
    }
    auto* test = const_cast<Expression*>(branch ? &*branch->conditions.front().expr : &match->expr);
    if (!test->type->isIntegral())
        return nullptr;
    const auto range = stmt.sourceRange;
    if (&yes->left() == &yes->right() && (!no || &no->left() == &no->right())) {
        if (!pureTaskExpression(*test))
            return nullptr;
        expansion.remaining = remaining;
        return nodes.emplace<ExpressionStatement>(*const_cast<AssignmentExpression*>(yes), range);
    }
    auto* key = branch ? nullptr : const_cast<Expression*>(match->items.front().expressions.front());
    if (!branch && (!key || !key->type->isIntegral()))
        return nullptr;
    auto& lhs = const_cast<Expression&>(yes->left());
    auto choose = [&](Expression* label, const Expression& a, const Expression& b) {
        const ConditionalExpression::Condition guard{taskGuard(nodes, *test, range, label)};
        return nodes.emplace<ConditionalExpression>(
            split ? *a.type : *lhs.type, nodes.copyFrom<ConditionalExpression::Condition>({&guard, 1}), range.start(),
            const_cast<Expression&>(a), const_cast<Expression&>(b), range, false, false);
    };
    if (split) {
        // The opposite branch leaves this slice untouched. Bind both
        // alternatives before committing either one to the caller.
        auto& alt = const_cast<Expression&>(no->left());
        auto* value = binary && test->type->isFourState()
                          ? choose(const_cast<Expression*>(match->items.back().expressions.front()), no->right(), alt)
                          : choose(key, alt, no->right());
        *otherWrite = nodes.emplace<AssignmentExpression>(std::nullopt, false, *alt.type, alt, *value, nullptr, range);
    } else if (binary && test->type->isFourState()) {
        // Only a four-state selector can miss both binary labels.
        // A fresh result then has its own type's default value.
        auto* initial = initialLocal(lhs, range);
        auto* second = const_cast<Expression*>(match->items.back().expressions.front());
        prior = choose(second, no->right(), initial ? *initial : lhs);
    } else if (no)
        prior = &no->right();
    auto* value = choose(key, yes->right(), prior ? *prior : lhs);
    expansion.remaining = remaining;
    auto* write = nodes.emplace<AssignmentExpression>(std::nullopt, false, *lhs.type, lhs, *value, nullptr, range);
    return nodes.emplace<ExpressionStatement>(*write, range);
}

// Evaluate only the induction variable in slang. Values from earlier passes
// remain symbolic in the function frame. A failed pass invalidates the call.
bool walkFunctionLoop(const slang::ast::ForLoopStatement& loop, TaskExpansion& expansion, auto& visit) {
    using namespace slang::ast;
    const auto* index = loop.loopVars.front();
    const auto* init = index->getInitializer();
    if (!init || index->lifetime != VariableLifetime::Automatic || !index->getType().isSimpleBitVector() ||
        !loop.initializers.empty() || !loop.stopExpr || loop.steps.size() != 1)
        return expansion.functionFailure("loop_header", loop.sourceRange.start());
    const auto& step = *loop.steps.front();
    if (const auto* op = step.as_if<UnaryExpression>()) {
        if (!OpInfo::isLValue(op->op) || namedSignal(op->operand()) != index)
            return expansion.functionFailure("loop_step", step.sourceRange.start());
    } else if (const auto* set = step.as_if<AssignmentExpression>();
               !set || set->isNonBlocking() || set->timingControl || namedSignal(set->left()) != index ||
               !pureTaskExpression(set->right()))
        return expansion.functionFailure("loop_step", step.sourceRange.start());

    size_t remaining = expansion.remaining;
    const auto* body = singleArm(&loop.body, expansion, remaining);
    const auto* write = body ? blockingWrite(*body) : nullptr;
    const auto* target = write ? namedSignal(write->left()) : nullptr;
    if (!target || target == index || target->kind != SymbolKind::Variable || instanceSignal(*target) ||
        !pureTaskExpression(write->right()))
        return expansion.functionFailure("loop_body", loop.body.sourceRange.start());
    if (!pureTaskExpression(*init))
        return expansion.functionFailure("loop_initial", init->sourceRange.start());
    if (!pureTaskExpression(*loop.stopExpr))
        return expansion.functionFailure("loop_condition", loop.stopExpr->sourceRange.start());
    // Charge the declaration and the loop once, and each execution of the
    // body including any sequential wrappers removed by singleArm.
    const size_t cost = expansion.remaining - remaining + 1;
    auto exhausted = [&] {
        expansion.stop("statements", taskBudget().statements, loop.sourceRange.start());
        return false;
    };
    if (expansion.remaining < 2)
        return exhausted();
    expansion.remaining -= 2;
    EvalContext eval(*index);
    eval.pushEmptyFrame();
    auto value = init->eval(eval);
    if (!value.isInteger() || value.integer().hasUnknown())
        return expansion.functionFailure("loop_initial", init->sourceRange.start());
    auto* counter = eval.createLocal(index, std::move(value));
    const auto& type = index->getType();
    while (true) {
        if (!counter || !counter->isInteger() || counter->integer().hasUnknown())
            return expansion.functionFailure("loop_step", step.sourceRange.start());
        // An increment can produce a widened integer. The next comparison
        // sees the value stored in the declared counter, including wrap.
        *counter = counter->convertToInt(type.getBitWidth(), type.isSigned(), type.isFourState());
        const auto more = loop.stopExpr->eval(eval);
        if (!more.isInteger() || more.integer().hasUnknown())
            return expansion.functionFailure("loop_condition", loop.stopExpr->sourceRange.start());
        if (more.isFalse())
            return true;
        if (expansion.remaining < cost)
            return exhausted();
        expansion.remaining -= cost;
        auto* previous = std::exchange(expansion.iteration, &eval);
        const bool valid = visit(*body, false);
        expansion.iteration = previous;
        if (!valid)
            return expansion.functionFailure("loop_body", body->sourceRange.start());
        if (!step.eval(eval))
            return expansion.functionFailure("loop_step", step.sourceRange.start());
    }
}

// Keep every assignment, including writes after assigning the function
// result. Join a trailing pair of returns only if both paths exit.
template <typename Visit>
bool walkFunctionBody(const slang::ast::Statement& stmt, TaskExpansion& expansion, Visit&& visit, bool last = true) {
    using namespace slang::ast;
    if (!expansion.remaining) {
        expansion.stop("statements", taskBudget().statements, stmt.sourceRange.start());
        return false;
    }
    --expansion.remaining;
    if (const auto* block = stmt.as_if<BlockStatement>())
        return block->blockKind == StatementBlockKind::Sequential &&
               walkFunctionBody(block->body, expansion, visit, last);
    if (const auto* list = stmt.as_if<StatementList>()) {
        for (size_t i = 0; i < list->list.size(); ++i) {
            const auto& item = *list->list[i];
            // Slang emits the loop-local declaration just before the for.
            if (const auto* decl = item.as_if<VariableDeclStatement>(); decl && i + 1 < list->list.size()) {
                const auto* loop = list->list[i + 1]->as_if<ForLoopStatement>();
                if (loop && loop->loopVars.size() == 1 && loop->loopVars.front() == &decl->symbol) {
                    if (!walkFunctionLoop(*loop, expansion, visit))
                        return false;
                    ++i;
                    continue;
                }
            }
            if (last && i + 2 == list->list.size() && list->list.back()->kind == StatementKind::Return) {
                const auto* branch = item.as_if<ConditionalStatement>();
                if (branch && !branch->ifFalse) {
                    size_t remaining = expansion.remaining;
                    const auto* arm = singleArm(&branch->ifTrue, expansion, remaining);
                    if (arm && arm->kind == StatementKind::Return) {
                        if (expansion.remaining < 2) {
                            expansion.stop("statements", taskBudget().statements, item.sourceRange.start());
                            return false;
                        }
                        expansion.remaining -= 2;
                        ConditionalStatement pair(branch->conditions, branch->check, branch->ifTrue, list->list.back(),
                                                  item.sourceRange);
                        return visit(pair, true);
                    }
                }
            }
            if (!walkFunctionBody(item, expansion, visit, last && i + 1 == list->list.size()))
                return false;
        }
        return true;
    }
    return visit(stmt, last);
}

const slang::ast::Statement* expandTask(const slang::ast::Expression& expr, TaskExpansion& expansion, size_t level,
                                        const slang::ast::Expression* destination = nullptr) {
    using namespace slang::ast;
    const auto* call = expr.as_if<CallExpression>();
    const auto* sub = call ? writingRoutine(*call, destination) : nullptr;
    if (!sub)
        return nullptr;
    if (level >= taskBudget().calls)
        return expansion.stop("call_depth", taskBudget().calls, expr.sourceRange.start());
    auto enter = [&](const SubroutineSymbol* next) {
        for (size_t i = 0; i < level; ++i)
            if (expansion.active[i] == next)
                return false;
        expansion.active[level] = next;
        return true;
    };
    if (!enter(sub))
        return nullptr;
    auto& nodes = sub->getParentScope()->getCompilation();
    auto args = call->arguments();
    auto formals = sub->getArguments();
    if (args.size() != formals.size())
        return nullptr;
    // A reference names a variable throughout the call. Copying its
    // entry value would miss later writes through a different alias.
    std::unordered_map<const ValueSymbol*, const NamedValueExpression*> references;
    auto addReference = [&](const FormalArgumentSymbol& port, const Expression& arg) {
        if (port.direction != ArgumentDirection::Ref || (port.flags & VariableFlags::RefStatic))
            return false;
        const auto* name = arg.as_if<NamedValueExpression>();
        return name && name->type->isSimpleBitVector() && port.getType().isMatching(*name->type) &&
               references.emplace(&port, name).second;
    };
    struct CopyOut {
        const FormalArgumentSymbol* port;
        const NamedValueExpression* actual;
    };
    std::vector<CopyOut> results;
    std::unordered_set<const ValueSymbol*> copyTargets;
    std::vector<size_t> pending;
    for (size_t i = 0; !destination && i < args.size(); ++i) {
        // An actual is evaluated once, before the task. Never duplicate
        // side effects or move them inside a branch.
        if (!args[i])
            return nullptr;
        const auto* port = formals[i];
        if (port->direction == ArgumentDirection::Out || port->direction == ArgumentDirection::InOut) {
            const auto* wrapper = args[i]->as_if<AssignmentExpression>();
            const auto* actual =
                wrapper && wrapper->isLValueArg() ? wrapper->left().as_if<NamedValueExpression>() : nullptr;
            if (level || !actual || !actual->type->isSimpleBitVector() ||
                !(instanceSignal(actual->symbol) || isBlockLocal(actual->symbol)) ||
                !port->getType().isMatching(*actual->type) || actual->type->getBitWidth() > taskBudget().expressions ||
                !copyTargets.insert(&actual->symbol).second)
                return nullptr;
            results.push_back({port, actual});
            continue;
        }
        if (port->direction != ArgumentDirection::In && !addReference(*port, *args[i]))
            return nullptr;
        bool needsBinding = false;
        args[i]->visit(makeVisitor([&](auto&, const AssignmentExpression&) { needsBinding = true; },
                                   [&](auto& v, const CallExpression& fn) {
                                       const auto name = fn.getSubroutineName();
                                       if (fn.isSystemCall() && (name == "$signed" || name == "$unsigned"))
                                           v.visitDefault(fn);
                                       else
                                           needsBinding = true;
                                   },
                                   [&](auto& v, const UnaryExpression& op) {
                                       needsBinding |= OpInfo::isLValue(op.op);
                                       v.visitDefault(op);
                                   }));
        if (needsBinding)
            pending.push_back(i);
    }

    if (!results.empty() && (!references.empty() || !pending.empty()))
        return nullptr;

    // Compose permutations of input formals before expanding the first
    // task that does actual work. Keep the call site for diagnostics.
    std::vector<const Expression*> forwarded;
    std::unordered_set<const SubroutineSymbol*> wrappers;
    while (!destination && results.empty() && references.empty() && pending.empty() && expansion.remaining &&
           args.size() <= expansion.expressions) {
        const auto& body = sub->getBody();
        const auto* block = body.as_if<BlockStatement>();
        if (block && block->blockKind != StatementBlockKind::Sequential)
            break;
        const auto* stmt = (block ? block->body : body).as_if<ExpressionStatement>();
        const auto* nested = stmt ? stmt->expr.as_if<CallExpression>() : nullptr;
        const auto* inner = nested ? localTask(*nested) : nullptr;
        if (!inner || inner->getArguments().size() != args.size() || nested->arguments().size() != args.size())
            break;
        std::unordered_map<const ValueSymbol*, const Expression*> bindings;
        for (size_t i = 0; i < args.size(); ++i)
            bindings.emplace(formals[i], args[i]);
        std::vector<const Expression*> next;
        size_t work = args.size();
        for (size_t i = 0; i < args.size(); ++i) {
            const auto* port = inner->getArguments()[i];
            const auto* arg = nested->arguments()[i];
            if (!arg)
                break;
            const auto* flip = arg->as_if<UnaryExpression>();
            if (flip && (flip->op != UnaryOperator::BitwiseNot || !flip->type->isMatching(*flip->operand().type)))
                break;
            const auto* ref = taskArgument(*port, flip ? &flip->operand() : arg);
            if (!ref || port->direction != ArgumentDirection::In)
                break;
            auto actual = bindings.extract(&ref->symbol);
            if (actual.empty())
                break;
            auto* value = actual.mapped();
            if (flip) {
                if (++work > expansion.expressions || !flip->type->isMatching(*value->type))
                    break;
                // Cancel pairs only beyond a second inversion. A wire
                // preserves Z but an even number of inversions does not.
                const auto* one = value->as_if<UnaryExpression>();
                const auto* two = one ? one->operand().as_if<UnaryExpression>() : nullptr;
                if (two && one->op == flip->op && two->op == flip->op && flip->type->isMatching(*two->type))
                    value = two;
                else
                    value = nodes.emplace<UnaryExpression>(flip->op, *flip->type, const_cast<Expression&>(*value),
                                                           flip->sourceRange, flip->opRange);
            }
            next.push_back(value);
        }
        if (next.size() != args.size())
            break;
        if (!wrappers.insert(sub).second || !enter(inner))
            return nullptr;
        // A forwarding wrapper contributes no statement to the rebuilt body.
        // Charge it once across the call tree, including begin/end wrappers.
        if (!expansion.forwarding)
            return expansion.stop("forwarding", taskBudget().forwarding, stmt->sourceRange.start());
        --expansion.forwarding;
        expansion.expressions -= work;
        sub = inner;
        formals = sub->getArguments();
        forwarded = std::move(next);
        args = forwarded;
    }

    // Keep the conversions at both the input and the assignment.
    bool singleUse = false;
    size_t uses = 0;
    struct Local {
        Expression* value = nullptr;
        size_t children = 0;
    };
    std::unordered_map<const ValueSymbol*, Local> locals;
    // An automatic output starts at its type default, even if the caller
    // initialized the actual. Only inout copies the incoming value. A static
    // output still holds what the previous call left, so it has no value yet.
    for (const auto& [port, actual] : results) {
        Expression* initial = const_cast<NamedValueExpression*>(actual);
        if (port->direction == ArgumentDirection::Out && port->lifetime == VariableLifetime::Static) {
            initial = nullptr;
        } else if (port->direction == ArgumentDirection::Out) {
            const auto& type = port->getType();
            initial =
                nodes.emplace<IntegerLiteral>(nodes, type, type.getDefaultValue().integer(), false, expr.sourceRange);
        }
        locals.emplace(port, Local{initial});
    }
    struct Part {
        BitSpan span;
        Local saved;
    };
    std::unordered_map<const ValueSymbol*, std::vector<Part>> parts;
    std::vector<const NamedValueExpression*> effects;
    auto noteEffect = [&](const NamedValueExpression& lhs) {
        if (instanceSignal(lhs.symbol) &&
            std::ranges::none_of(effects, [&](const auto* seen) { return &seen->symbol == &lhs.symbol; }))
            effects.push_back(&lhs);
    };
    auto save = [&](const NamedValueExpression& lhs, Local value) {
        noteEffect(lhs);
        parts.erase(&lhs.symbol);
        locals[&lhs.symbol] = value;
    };
    // A read of a value written in this call never sees the previous Q.
    auto noteRead = [&](const NamedValueExpression& name) {
        const auto& symbol = name.symbol;
        if (instanceSignal(symbol) && !expansion.targets.contains(&name) &&
            std::ranges::find(expansion.substituted, &symbol) == expansion.substituted.end())
            expansion.substituted.push_back(&symbol);
    };
    auto initialLocal = [&](const Expression& lhs, slang::SourceRange range) -> Expression* {
        const auto* name = lhs.as_if<NamedValueExpression>();
        if (!name || name->symbol.kind != SymbolKind::Variable ||
            name->symbol.as<VariableSymbol>().lifetime == VariableLifetime::Static || !lhs.type->isSimpleBitVector() ||
            lhs.type->getBitWidth() > taskBudget().expressions)
            return nullptr;
        const auto it = locals.find(&name->symbol);
        if (it == locals.end() || it->second.value || parts.contains(&name->symbol))
            return nullptr;
        return nodes.emplace<IntegerLiteral>(nodes, *lhs.type, lhs.type->getDefaultValue().integer(), false, range);
    };
    auto reuse = [&](const Local& saved, const Expression& e) -> Expression* {
        if (saved.children > expansion.expressions)
            return expansion.stop("expressions", taskBudget().expressions, e.sourceRange.start());
        expansion.expressions -= saved.children;
        return saved.value;
    };
    // Reassemble a shared binding now. Reads issued in the rest of this
    // call see the updated lanes, while earlier scheduled writes keep
    // their call-entry expressions.
    auto reassemble = [&](auto&& read, const NamedValueExpression& base, unsigned depth) -> Expression* {
        const auto reads = expansion.substituted.size();
        auto* word = read(read, base, depth);
        expansion.substituted.resize(reads); // Joining lanes is not a read in the RTL.
        parts.erase(&base.symbol);
        return word && base.type->isEquivalent(*word->type) ? word : nullptr;
    };
    // Bind the alternative before either slice changes. The guard can
    // itself read a bit written by the first arm.
    auto overlay = [&](auto&& bind, const NamedValueExpression& lhs, Part first, const AssignmentExpression* second,
                       unsigned depth) {
        if (second) {
            const auto start = expansion.expressions;
            auto* other = bind(bind, second->right(), depth);
            if (!other || !second->left().type->isEquivalent(*other->type))
                return false;
            parts[&lhs.symbol].push_back(
                {*constantBitSpan(second->left()), {other, start - expansion.expressions - 1}});
        }
        parts[&lhs.symbol].push_back(first);
        return true;
    };
    // Argument evaluation is unordered. Allow effects in a complete call
    // expression only when no sibling depends on the same mutable value.
    // An entry without a write site is a read. Retain a writer even if
    // a later argument only reads it, for the RTL panel and JSON report.
    using Accesses = std::unordered_map<const ValueSymbol*, std::optional<slang::SourceLocation>>;
    Accesses* current = nullptr;
    auto bindActual = [&](auto&& bind, const Expression& arg, unsigned depth, Accesses& siblings,
                          bool allowWrites) -> Expression* {
        if (!allowWrites)
            return bind(bind, arg, depth);
        Accesses actual;
        auto* parent = std::exchange(current, &actual);
        auto* result = bind(bind, arg, depth, false, allowWrites);
        current = parent;
        if (!result)
            return nullptr;
        const ValueSymbol* conflict = nullptr;
        slang::SourceLocation site;
        for (const auto& [signal, write] : actual) {
            const auto [prev, added] = siblings.emplace(signal, write);
            if (!added && (write || prev->second) &&
                (!conflict || signal->getHierarchicalPath() < conflict->getHierarchicalPath())) {
                conflict = signal;
                site = write ? *write : *prev->second;
            }
            if (parent && write)
                (*parent)[signal] = write;
            else if (parent)
                parent->try_emplace(signal);
        }
        return conflict ? expansion.stop("argument_order", 0, site, conflict) : result;
    };
    // Resolve the guard after binding this call. Procedural tests use case
    // equality, while an X/Z ternary may still merge its operands.
    auto boundChoice = [&](const Expression& test) -> std::optional<bool> {
        EvalContext eval(*sub);
        const auto value = test.eval(eval);
        if (!value.isInteger() || value.integer().hasUnknown())
            return std::nullopt;
        return value.isTrue();
    };
    auto bind = [&](auto&& self, const Expression& e, unsigned depth, bool underlying = false,
                    bool allowWrites = false) -> Expression* {
        if (depth > taskBudget().depth)
            return expansion.stop("expression_depth", taskBudget().depth, e.sourceRange.start());
        if (!expansion.expressions)
            return expansion.stop("expressions", taskBudget().expressions, e.sourceRange.start());
        --expansion.expressions;
        const auto* ref = e.as_if<NamedValueExpression>();
        const auto* base = ref ? ref : packedTaskBase(e);
        if (base && !underlying && !parts.empty()) {
            if (auto it = parts.find(&base->symbol); it != parts.end()) {
                const auto read = constantBitSpan(e);
                if (!read)
                    return nullptr;
                // Work from the MSB down. The last store covering that bit
                // wins until a more recent store starts or the store ends.
                std::vector<Expression*> pieces;
                for (auto hi = read->lsb + read->width; hi > read->lsb;) {
                    const Part* source = nullptr;
                    auto lo = read->lsb;
                    for (const auto& part : std::views::reverse(it->second)) {
                        if (part.span.lsb >= hi)
                            continue;
                        const auto end = part.span.lsb + part.span.width;
                        if (end >= hi) {
                            source = &part;
                            lo = std::max(lo, part.span.lsb);
                            break;
                        }
                        lo = std::max(lo, end);
                    }
                    if (!source && pieces.empty() && lo == read->lsb)
                        break; // No overlap. Bind the original expression below.
                    if (source) {
                        noteRead(*base);
                        if (current && instanceSignal(base->symbol))
                            current->try_emplace(&base->symbol);
                    }
                    auto* piece = source ? reuse(source->saved, e) : self(self, *base, depth, true);
                    if (!piece || !piece->type->isIntegral())
                        return nullptr;
                    const auto start = source ? source->span.lsb : 0;
                    const bool slice = hi - lo != piece->type->getBitWidth();
                    const size_t cost = (slice ? 3 : 0) + (pieces.empty() && lo == read->lsb ? 0 : 1);
                    if (cost > expansion.expressions)
                        return expansion.stop("expressions", taskBudget().expressions, e.sourceRange.start());
                    expansion.expressions -= cost;
                    if (slice) {
                        const ASTContext context(*sub, LookupLocation::max);
                        piece = &Expression::buildPackedSelectTree(
                            nodes, *piece, {int32_t(hi - start - 1), int32_t(lo - start)}, context);
                    }
                    if (piece->bad() || piece->type->getBitWidth() != hi - lo)
                        return nullptr;
                    pieces.push_back(piece);
                    hi = lo;
                }
                // A slice of {1'b0, x} can be the literal, which is two-state.
                if (pieces.size() == 1)
                    return pieces.front()->type->isEquivalent(*e.type)
                               ? pieces.front()
                               : nodes.emplace<ConversionExpression>(*e.type, ConversionKind::Implicit, *pieces.front(),
                                                                     e.sourceRange);
                if (!pieces.empty())
                    return nodes.emplace<ConcatenationExpression>(*e.type, nodes.copyFrom<Expression*>(pieces),
                                                                  e.sourceRange);
            }
        }
        if (ref) {
            if (expansion.iteration)
                if (const auto* value = expansion.iteration->findLocal(&ref->symbol))
                    return nodes.emplace<IntegerLiteral>(nodes, *e.type, value->integer(), false, e.sourceRange);
            if (auto alias = references.find(&ref->symbol); alias != references.end()) {
                // A variable in the calling always block is outside this
                // frame. The block's normal reaching-write pass binds it.
                if (!level && isBlockLocal(alias->second->symbol) && !locals.contains(&alias->second->symbol))
                    return const_cast<NamedValueExpression*>(alias->second);
                const auto reads = expansion.substituted.size();
                auto* value = self(self, *alias->second, depth + 1);
                if (expansion.targets.contains(ref))
                    expansion.substituted.resize(reads);
                return value;
            }
            if (current && instanceSignal(ref->symbol))
                current->try_emplace(&ref->symbol);
            if (const auto it = locals.find(&ref->symbol); it != locals.end()) {
                if (!it->second.value)
                    return expansion.stop("local_value", 0, e.sourceRange.start(), &ref->symbol);
                noteRead(*ref);
                return reuse(it->second, e);
            }
            for (size_t i = 0; i < formals.size(); ++i)
                if (&ref->symbol == formals[i] && args[i]->type->isEquivalent(*e.type)) {
                    ++uses;
                    return const_cast<Expression*>(args[i]);
                }
            // A function in a nested call may read the parent task's
            // formals. Its caller substitutes those when this body returns.
            const bool parent = level && declaredIn(ref->symbol, *expansion.active[level - 1]);
            return !singleUse && (parent || instanceSignal(ref->symbol)) ? const_cast<Expression*>(&e) : nullptr;
        }
        if (e.kind == ExpressionKind::IntegerLiteral || e.kind == ExpressionKind::UnbasedUnsizedIntegerLiteral)
            return const_cast<Expression*>(&e);
        if (const auto* concat = e.as_if<ConcatenationExpression>(); concat && e.type->isIntegral() && !singleUse) {
            std::vector<Expression*> parts;
            for (const auto* item : concat->operands()) {
                auto* part = self(self, *item, depth + 1);
                if (!part)
                    return nullptr;
                parts.push_back(part);
            }
            return nodes.emplace<ConcatenationExpression>(*e.type, nodes.copyFrom<Expression*>(parts), e.sourceRange);
        }
        if (const auto* rep = e.as_if<ReplicationExpression>();
            rep && e.type->isIntegral() && rep->count().getConstant() && !singleUse) {
            if (auto* part = self(self, rep->concat(), depth + 1))
                return nodes.emplace<ReplicationExpression>(*e.type, rep->count(), *part, e.sourceRange);
            return nullptr;
        }
        if (base) {
            auto* arg = self(self, *base, depth + 1, true);
            if (!arg)
                return nullptr;
            if (!singleUse)
                if (const auto* part = selectedOperand(e, *arg))
                    return const_cast<Expression*>(part);
            // Equivalent packed arguments can have different index ranges.
            if (!base->type->isMatching(*arg->type))
                arg =
                    nodes.emplace<ConversionExpression>(*base->type, ConversionKind::Implicit, *arg, arg->sourceRange);
            if (const auto* bit = e.as_if<ElementSelectExpression>())
                return nodes.emplace<ElementSelectExpression>(*e.type, *arg, bit->selector(), e.sourceRange);
            const auto& slice = e.as<RangeSelectExpression>();
            return nodes.emplace<RangeSelectExpression>(slice.getSelectionKind(), *e.type, *arg, slice.left(),
                                                        slice.right(), e.sourceRange);
        }
        // A runtime index can read any lane, so bind the whole word.
        const auto* bit = e.as_if<ElementSelectExpression>();
        const auto* slice = e.as_if<RangeSelectExpression>();
        if ((bit || slice) && !singleUse) {
            const auto* word = (bit ? bit->value() : slice->value()).as_if<NamedValueExpression>();
            if (!word || !word->type->isSimpleBitVector())
                return nullptr;
            auto* value = self(self, *word, depth + 1);
            auto* index = value ? self(self, bit ? bit->selector() : slice->left(), depth + 1) : nullptr;
            if (!index)
                return nullptr;
            // An actual such as a parameter can fix the lane at this call.
            // Test it first, because slang also caches a failed evaluation.
            if (!index->getConstant() && constantValue(*index, {}, *sub)) {
                EvalContext cache(ASTContext(*sub, LookupLocation::max), EvalFlags::CacheResults);
                index->eval(cache);
            }
            if (!word->type->isMatching(*value->type))
                value = nodes.emplace<ConversionExpression>(*word->type, ConversionKind::Implicit, *value,
                                                            value->sourceRange);
            if (bit)
                return nodes.emplace<ElementSelectExpression>(*e.type, *value, *index, e.sourceRange);
            return nodes.emplace<RangeSelectExpression>(slice->getSelectionKind(), *e.type, *value, *index,
                                                        slice->right(), e.sourceRange);
        }
        // Preserve slang's constant value on unchanged mask expressions.
        // Rebuilding even the implicit bit-to-logic cast loses that value.
        if (const auto* conv = e.as_if<ConversionExpression>();
            conv &&
            (conv->isImplicit() || (conv->conversionKind == ConversionKind::Explicit && e.type->isSimpleBitVector() &&
                                    conv->operand().type->isSimpleBitVector()))) {
            if (auto* operand = self(self, conv->operand(), depth + 1, false, allowWrites)) {
                if (operand == &conv->operand())
                    return const_cast<Expression*>(&e);
                return nodes.emplace<ConversionExpression>(*e.type, conv->conversionKind, *operand, e.sourceRange);
            }
        }
        if (const auto* cast = e.as_if<CallExpression>();
            cast && cast->isSystemCall() && cast->arguments().size() == 1 &&
            (cast->getSubroutineName() == "$signed" || cast->getSubroutineName() == "$unsigned")) {
            // Preserve the sign change until the enclosing width conversion.
            if (auto* value = self(self, *cast->arguments()[0], depth + 1, false, allowWrites);
                value && value->type->isIntegral() && value->type->getBitWidth() == e.type->getBitWidth())
                return nodes.emplace<ConversionExpression>(*e.type, ConversionKind::Explicit, *value, e.sourceRange);
            return nullptr;
        }
        if (const auto* fn = e.as_if<CallExpression>(); fn && !singleUse) {
            const auto* callee = localFunction(*fn);
            if (!callee || !callee->returnValVar || !e.type->isSimpleBitVector())
                return nullptr;
            const auto ports = callee->getArguments();
            const auto inputs = fn->arguments();
            if (inputs.size() != ports.size())
                return nullptr;
            // Even a discarded argument can write the caller's state.
            Accesses siblings;
            std::vector<Local> copies;
            for (size_t i = 0; i < inputs.size(); ++i) {
                if (!inputs[i] || locals.contains(ports[i]) ||
                    (ports[i]->direction != ArgumentDirection::In && ports[i]->direction != ArgumentDirection::Ref))
                    return nullptr;
                const auto before = expansion.expressions;
                const auto reads = expansion.substituted.size();
                auto* arg = bindActual(self, *inputs[i], depth + 1, siblings, allowWrites);
                if (ports[i]->direction == ArgumentDirection::Ref)
                    expansion.substituted.resize(reads); // The callee's own reads count, not the binding.
                if (!arg || !ports[i]->getType().isEquivalent(*arg->type))
                    return nullptr;
                copies.push_back({arg, before - expansion.expressions - 1});
            }

            // Bind the return and every shared assignment in source order.
            // Install the frame after evaluating the inputs, so f(f(x)) works.
            if (!locals.try_emplace(callee->returnValVar).second)
                return nullptr;
            std::vector<const ValueSymbol*> frame{callee->returnValVar};
            for (size_t i = 0; i < ports.size(); ++i) {
                if (ports[i]->direction == ArgumentDirection::Ref && !addReference(*ports[i], *inputs[i]))
                    return nullptr;
                locals.emplace(ports[i], copies[i]);
                frame.push_back(ports[i]);
            }
            const bool ok = walkFunctionBody(callee->getBody(), expansion, [&](const Statement& stmt, bool last) {
                if (const auto* ret = stmt.as_if<ReturnStatement>()) {
                    if (!last || !ret->expr)
                        return false;
                    auto* value = self(self, *ret->expr, depth + 1, false, allowWrites);
                    locals.at(callee->returnValVar).value = value;
                    return value != nullptr;
                }
                if (const auto* decl = stmt.as_if<VariableDeclStatement>()) {
                    const auto& local = decl->symbol;
                    if (last || !declaredIn(local, *callee) || !local.getType().isSimpleBitVector() ||
                        local.getInitializer())
                        return false;
                    frame.push_back(&local);
                    return locals.try_emplace(&local).second;
                }
                // Merge writes to one target. The selector and either
                // alternative still have to be free of nested writes.
                const bool choice = stmt.kind == StatementKind::Conditional || stmt.kind == StatementKind::Case;
                const AssignmentExpression* second = nullptr;
                const auto* update = choice ? localChoice(nodes, stmt, *callee, expansion, initialLocal, nullptr, last,
                                                          allowWrites, &second)
                                            : &stmt;
                const auto* write = update ? blockingWrite(*update) : nullptr;
                if (!choice)
                    write = indexedFunctionWrite(nodes, *callee, write, expansion);
                if (!write)
                    return false;
                const auto* part = packedTaskBase(write->left());
                const auto* lhs = part ? part : write->left().as_if<NamedValueExpression>();
                if (!lhs || !lhs->type->isSimpleBitVector() || ((choice || part) && references.contains(&lhs->symbol)))
                    return false;
                if (auto alias = references.find(&lhs->symbol); alias != references.end()) {
                    if (!instanceSignal(alias->second->symbol))
                        return false;
                    lhs = alias->second;
                }
                const bool shared = instanceSignal(lhs->symbol);
                if (shared ? !allowWrites : !locals.contains(&lhs->symbol))
                    return false;
                if (&write->left() == &write->right())
                    return true;
                const auto before = expansion.expressions;
                auto* value = self(self, write->right(), depth + 1, false, allowWrites);
                if (!value || !write->left().type->isEquivalent(*value->type))
                    return false;
                if (part) {
                    // Reuse the slice overlay for untouched gaps and reversed ranges.
                    const Part first{*constantBitSpan(write->left()), {value, before - expansion.expressions - 1}};
                    if (!overlay(self, *lhs, first, second, depth + 1))
                        return false;
                    value = reassemble(self, *lhs, depth + 1);
                    if (!value)
                        return false;
                }
                if (shared && current)
                    (*current)[&lhs->symbol] = lhs->sourceRange.start();
                save(*lhs, {value, before - expansion.expressions - 1});
                return true;
            });
            auto* value = ok ? locals.at(callee->returnValVar).value : nullptr;
            for (const auto* local : frame) {
                locals.erase(local);
                references.erase(local);
            }
            if (!value || !value->type->isEquivalent(*e.type)) {
                // An opaque call can hide a write or turn its address into
                // payload. Keep the index site distinct from the caller.
                if (!expansion.kind && !expansion.unresolvedFunction)
                    callee->getBody().visit(makeVisitor(
                        [&](auto&, const ForLoopStatement&) {
                            expansion.functionFailure("function_body", callee->location);
                        },
                        [&](auto&, const AssignmentExpression& assign) {
                            const auto& lhs = assign.left();
                            const auto* bit = lhs.as_if<ElementSelectExpression>();
                            const auto* range = lhs.as_if<RangeSelectExpression>();
                            const auto* index = bit ? &bit->selector() : range ? &range->left() : nullptr;
                            if (index && !index->getConstant())
                                expansion.functionFailure("function_body", callee->location);
                        },
                        [](auto&, const Expression&) {}));
                return nullptr;
            }
            return value;
        }
        if (const auto* op = e.as_if<UnaryExpression>(); op && !OpInfo::isLValue(op->op)) {
            // Keep one or two inversions because ~~Z evaluates to X.
            while (op->op == UnaryOperator::BitwiseNot && expansion.expressions >= 2) {
                const auto* next = op->operand().as_if<UnaryExpression>();
                const auto* last = next ? next->operand().as_if<UnaryExpression>() : nullptr;
                if (!last || next->op != op->op || last->op != op->op || !next->type->isMatching(*op->type) ||
                    !last->type->isMatching(*op->type))
                    break;
                op = last;
                expansion.expressions -= 2;
            }
            if (auto* operand = self(self, op->operand(), depth + 1)) {
                if (operand == &op->operand())
                    return const_cast<UnaryExpression*>(op);
                return nodes.emplace<UnaryExpression>(op->op, *op->type, *operand, op->sourceRange, op->opRange);
            }
        }
        if (const auto* op = e.as_if<BinaryExpression>()) {
            if (singleUse && OpInfo::isShortCircuit(op->op))
                return nullptr;
            auto* lhs = self(self, op->left(), depth + 1);
            auto* rhs = self(self, op->right(), depth + 1);
            if (lhs == &op->left() && rhs == &op->right())
                return const_cast<Expression*>(&e);
            if (lhs && rhs)
                return nodes.emplace<BinaryExpression>(op->op, *e.type, *lhs, *rhs, e.sourceRange, op->opRange);
        }
        if (const auto* mux = e.as_if<ConditionalExpression>();
            mux && !singleUse && mux->conditions.size() == 1 && !mux->conditions.front().pattern) {
            if (expansion.iteration) {
                const auto test = mux->conditions.front().expr->eval(*expansion.iteration);
                if (test.isInteger() && !test.integer().hasUnknown()) {
                    const auto& arm = test.isTrue() ? mux->left() : mux->right();
                    return arm.type->isEquivalent(*e.type) ? self(self, arm, depth + 1) : nullptr;
                }
            }
            const auto* select = self(self, *mux->conditions.front().expr, depth + 1);
            if (!select)
                return nullptr;
            if (const auto choice = boundChoice(*select)) {
                const auto& arm = *choice ? mux->left() : mux->right();
                if (arm.type->isEquivalent(*e.type))
                    return self(self, arm, depth + 1);
            }
            auto* yes = self(self, mux->left(), depth + 1);
            auto* no = self(self, mux->right(), depth + 1);
            if (!yes || !no)
                return nullptr;
            if (sameTaskSignal(*yes, *no) && yes->type->isMatching(*e.type))
                return yes;
            const ConditionalExpression::Condition condition{select};
            return nodes.emplace<ConditionalExpression>(
                *e.type, nodes.copyFrom<ConditionalExpression::Condition>({&condition, 1}), mux->opLoc, *yes, *no,
                e.sourceRange, mux->knownSide() != nullptr, mux->knownSide() == &mux->left());
        }
        return nullptr;
    };

    // A lone opaque expression can retain its original evaluation point
    // on one unconditional use, provided no effects have been substituted.
    Accesses siblings;
    auto keepWhole = [&](const Expression& arg, const TaskExpansion& saved) {
        singleUse = true;
        expansion = saved;
        if (callsWriter(arg))
            expansion.opaque = &arg;
    };
    for (const auto i : pending) {
        const auto saved = expansion;
        auto* value = bindActual(bind, *args[i], 0, siblings, !level);
        if (value && value->type->isEquivalent(formals[i]->getType()))
            locals.emplace(formals[i], Local{value, saved.expressions - expansion.expressions - 1});
        else if (!level && args.size() == 1 && effects.empty() && keepsState(*args[i])) {
            // The function hides a register. Its arguments still decide the value.
            keepWhole(*args[i], saved);
        } else if (expansion.unresolvedFunction)
            return expansion.unknownWrite(args[i]->sourceRange.start(), formals[i], "argument");
        else if (!expansion.kind && !level && args.size() == 1 && effects.empty()) {
            keepWhole(*args[i], saved);
        } else {
            return nullptr;
        }
    }
    if (!effects.empty()) {
        for (size_t i = 0; i < args.size(); ++i) {
            if (locals.contains(formals[i]))
                continue;
            const ValueExpressionBase* conflict = nullptr;
            args[i]->visit(makeVisitor([&](auto&, const ValueExpressionBase& ref) {
                if (auto it = siblings.find(&ref.symbol); it != siblings.end() && it->second && !conflict)
                    conflict = &ref;
            }));
            if (conflict)
                return expansion.stop("argument_order", 0, *siblings.at(&conflict->symbol), &conflict->symbol);
        }
    }

    // Only adjacent unconditional writes to an automatic local can be
    // skipped here. A scheduled assignment between them samples its input.
    auto simpleWrite = [&](const Statement& stmt) -> std::pair<const ValueSymbol*, std::optional<BinaryOperator>> {
        const auto* write = blockingWrite(stmt);
        if (!write)
            return {};
        const auto* lhs = write->left().as_if<NamedValueExpression>();
        // A formal on the RHS can read an earlier write to itself.
        if (!lhs || lhs->symbol.kind == SymbolKind::FormalArgument || !locals.contains(&lhs->symbol))
            return {};
        const auto& value = write->right();
        if (const auto* input = value.as_if<NamedValueExpression>();
            input && input->symbol.kind == SymbolKind::FormalArgument)
            return {&lhs->symbol, std::nullopt};
        // Keep one self AND or OR. It still maps Z to X.
        const auto* op = value.as_if<BinaryExpression>();
        if (op && (op->op == BinaryOperator::BinaryAnd || op->op == BinaryOperator::BinaryOr) &&
            namedSignal(op->left()) == &lhs->symbol && namedSignal(op->right()) == &lhs->symbol &&
            value.type->isEquivalent(*lhs->type))
            return {&lhs->symbol, op->op};
        return {};
    };

    // Adjacent if (g) and if (!g) define an automatic local on every
    // binary launch. Neither writes on X/Z. Bind both RHSs in the original
    // frame so a read of the unwritten local still reports a gap.
    auto complementary = [&](const ConditionalStatement& a, const ConditionalStatement& b) -> const Statement* {
        if (a.ifFalse || b.ifFalse || a.conditions.size() != 1 || b.conditions.size() != 1)
            return nullptr;
        auto guard = [](const ConditionalStatement& branch) {
            const auto& test = *branch.conditions.front().expr;
            const auto* op = test.as_if<UnaryExpression>();
            const bool negated = op && op->op == UnaryOperator::LogicalNot;
            const auto& value = negated ? op->operand() : test;
            return std::pair{value.type->isIntegral() && value.type->getBitWidth() == 1 ? namedSignal(value) : nullptr,
                             negated};
        };
        const auto [g, inverted] = guard(a);
        if (!g || guard(b) != std::pair{g, !inverted})
            return nullptr;
        const auto* first = blockingWrite(a.ifTrue);
        const auto* second = blockingWrite(b.ifTrue);
        const auto* lhs = first ? first->left().as_if<NamedValueExpression>() : nullptr;
        if (!lhs || !second || namedSignal(second->left()) != &lhs->symbol || &lhs->symbol == g)
            return nullptr;
        const auto* initial = initialLocal(*lhs, a.sourceRange);
        if (!initial)
            return nullptr;
        const auto* firstUpdate = localChoice(nodes, a, *sub, expansion, initialLocal, initial);
        const auto* write = firstUpdate ? blockingWrite(*firstUpdate) : nullptr;
        return write ? localChoice(nodes, b, *sub, expansion, initialLocal, &write->right()) : nullptr;
    };

    auto store = [&](const NamedValueExpression& base, const AssignmentExpression& update, Local saved,
                     const AssignmentExpression* paired = nullptr) {
        if (update.left().kind == ExpressionKind::NamedValue) {
            save(base, saved);
            return true;
        }
        if (!overlay(bind, base, {*constantBitSpan(update.left()), saved}, paired, 0))
            return false;
        // Join a shared word only at return. Doing it here would copy every
        // lane again on each repeated bit write.
        noteEffect(base);
        return true;
    };

    // Each branch has its own blocking assignment order. Read back just
    // the affected slices before restoring the caller's entry bindings.
    auto mergeArms = [&](const ConditionalStatement& branch, const std::vector<TaskSlice>& targets,
                         auto&& evaluate) -> const Statement* {
        const auto where = branch.sourceRange;
        const auto start = expansion.expressions;
        auto* test = bind(bind, *taskGuard(nodes, *branch.conditions.front().expr, where), 0);
        if (!test)
            return nullptr;
        if (const auto choice = boundChoice(*test)) {
            const auto* body = *choice ? &branch.ifTrue : branch.ifFalse;
            return body ? evaluate(*body) : nodes.emplace<EmptyStatement>(where);
        }
        const auto testSize = start - expansion.expressions;
        const auto saved = locals;
        const auto slices = parts;
        const auto count = effects.size();
        auto arm = [&](const Statement* body, std::vector<Local>& values) {
            if (body) {
                if (!evaluate(*body))
                    return false;
            }
            const auto reads = expansion.substituted.size();
            for (const auto& target : targets) {
                const auto before = expansion.expressions;
                const auto& lhs = target.write->left();
                auto* value = bind(bind, lhs, 0);
                if (!value || !value->type->isEquivalent(*lhs.type))
                    return false;
                values.push_back({value, before - expansion.expressions - 1});
            }
            expansion.substituted.resize(reads); // Joining arms is not a read in the RTL.
            locals = saved;
            parts = slices;
            effects.resize(count);
            return true;
        };
        std::vector<Local> yes, no;
        if (!arm(&branch.ifTrue, yes) || !arm(branch.ifFalse, no))
            return nullptr;
        const ConditionalExpression::Condition guard{test};
        for (size_t i = 0; i < targets.size(); ++i) {
            const auto& target = targets[i];
            auto value = yes[i];
            if (!sameTaskSignal(*value.value, *no[i].value)) {
                const auto cost = 1 + (i ? testSize : 0);
                if (cost > expansion.expressions)
                    return expansion.stop("expressions", taskBudget().expressions, where.start());
                expansion.expressions -= cost;
                value.value = nodes.emplace<ConditionalExpression>(
                    *target.write->left().type, nodes.copyFrom<ConditionalExpression::Condition>({&guard, 1}),
                    where.start(), *yes[i].value, *no[i].value, where, false, false);
                value.children += 2 + testSize + no[i].children;
            }
            if (!store(*target.base, *target.write, value))
                return nullptr;
        }
        return nodes.emplace<EmptyStatement>(expr.sourceRange);
    };

    // Reuse the normal statement visitors so all consumers see the same
    // guards and nonblocking write order. Reject the whole call on a gap.
    auto expand = [&](auto&& self, const Statement& stmt, bool guarded,
                      const AssignmentExpression* alternative = nullptr) -> const Statement* {
        if (!expansion.remaining) {
            // A synthetic statement list can have no location of its own.
            const auto site = stmt.sourceRange.start();
            return expansion.stop("statements", taskBudget().statements, site ? site : sub->location);
        }
        --expansion.remaining;
        if (const auto site = stmt.sourceRange.start())
            expansion.visiting = site;
        if (const auto* block = stmt.as_if<BlockStatement>())
            return block->blockKind == StatementBlockKind::Sequential ? self(self, block->body, guarded) : nullptr;
        if (singleUse && stmt.kind != StatementKind::ExpressionStatement)
            return nullptr;
        if (const auto* list = stmt.as_if<StatementList>()) {
            std::vector<const Statement*> items;
            const auto skip = redundantTaskWrites(*list);
            for (size_t i = 0; i < list->list.size(); ++i) {
                const auto* child = list->list[i];
                if (!skip.empty() && skip[i] && expansion.expressions >= 2) {
                    expansion.expressions -= 2;
                    continue;
                }
                if (!guarded && !locals.empty() && expansion.expressions && i + 1 < list->list.size()) {
                    const auto current = simpleWrite(*child);
                    if (current.first && current == simpleWrite(*list->list[i + 1])) {
                        --expansion.expressions;
                        continue;
                    }
                    const auto* first = child->as_if<ConditionalStatement>();
                    const auto* second = list->list[i + 1]->as_if<ConditionalStatement>();
                    if (first && second && expansion.remaining >= 4) {
                        if (const auto* both = complementary(*first, *second)) {
                            // Each original if also charged its synthesized write.
                            expansion.remaining -= 3;
                            ++i;
                            child = both;
                        }
                    }
                }
                const auto* item = self(self, *child, guarded);
                if (!item)
                    return nullptr;
                if (item->kind != StatementKind::Empty)
                    items.push_back(item);
            }
            if (items.size() == 1)
                return items.front();
            return nodes.emplace<StatementList>(nodes.copyFrom<const Statement*>(items), expr.sourceRange);
        }
        if (const auto* decl = stmt.as_if<VariableDeclStatement>()) {
            const auto& local = decl->symbol;
            if (guarded || !declaredIn(local, *sub) || !local.getType().isSimpleBitVector() || local.getInitializer())
                return nullptr;
            locals.try_emplace(&local);
            return nodes.emplace<EmptyStatement>(expr.sourceRange);
        }
        if (!guarded && (stmt.kind == StatementKind::Conditional || stmt.kind == StatementKind::Case)) {
            const AssignmentExpression* second = nullptr;
            if (const auto* update = localChoice(nodes, stmt, *sub, expansion, initialLocal, nullptr, false,
                                                 !level && !singleUse, &second))
                return self(self, *update, false, second);
        }
        if (const auto* branch = stmt.as_if<ConditionalStatement>()) {
            if (branch->conditions.size() != 1 || branch->conditions[0].pattern)
                return nullptr;
            if (!guarded && !level && references.empty()) {
                const auto targets = branchSlices(*branch, expansion);
                if (expansion.kind)
                    return nullptr;
                if (!targets.empty())
                    return mergeArms(*branch, targets, [&](const auto& arm) { return self(self, arm, false); });
            }
            const auto* condition = bind(bind, *branch->conditions[0].expr, 0);
            const auto* yes = self(self, branch->ifTrue, true);
            const auto* no = branch->ifFalse ? self(self, *branch->ifFalse, true) : nullptr;
            if (!condition || !yes || (branch->ifFalse && !no))
                return nullptr;
            if (no && branch->check == UniquePriorityCheck::None && sameTaskCopy(*yes, *no))
                return yes;
            const ConditionalStatement::Condition guard{condition};
            return nodes.emplace<ConditionalStatement>(nodes.copyFrom<ConditionalStatement::Condition>({&guard, 1}),
                                                       branch->check, *yes, no, expr.sourceRange);
        }
        if (const auto* choice = stmt.as_if<CaseStatement>()) {
            const auto* selector = bind(bind, choice->expr, 0);
            if (!selector)
                return nullptr;
            // Preserve first-match priority and the original wildcard mode.
            // Case items can themselves refer to task inputs.
            std::vector<CaseStatement::ItemGroup> items;
            for (const auto& item : choice->items) {
                std::vector<const Expression*> keys;
                for (const auto* key : item.expressions) {
                    const auto* value = key ? bind(bind, *key, 0) : nullptr;
                    if (!value)
                        return nullptr;
                    keys.push_back(value);
                }
                const auto* body = self(self, *item.stmt, true);
                if (!body)
                    return nullptr;
                items.push_back({nodes.copyFrom<const Expression*>(keys), body});
            }
            const auto* fallback = choice->defaultCase ? self(self, *choice->defaultCase, true) : nullptr;
            if (choice->defaultCase && !fallback)
                return nullptr;
            return nodes.emplace<CaseStatement>(choice->condition, choice->check, *selector,
                                                nodes.copyFrom<CaseStatement::ItemGroup>(items), fallback,
                                                expr.sourceRange);
        }
        const auto* effect = stmt.as_if<ExpressionStatement>();
        if (effect && effect->expr.kind == ExpressionKind::Call) {
            if (singleUse)
                return nullptr;
            // Resolve the child's locals first, then substitute the caller's
            // arguments. Charge both passes to the same statement budget.
            const auto* body = expandTask(effect->expr, expansion, level + 1);
            return body ? self(self, *body, guarded) : nullptr;
        }
        const auto* write = effect ? effect->expr.as_if<AssignmentExpression>() : nullptr;
        if (!write || write->timingControl || (!results.empty() && write->isNonBlocking()))
            return nullptr;
        const auto* lhs = write->left().as_if<NamedValueExpression>();
        // A complete RHS is evaluated here, even for an NBA. Do not hoist a
        // guarded effect or commit writes in a child frame before rebinding.
        const bool orderedRhs = !guarded && !level && !singleUse;
        if (!write->isNonBlocking()) {
            // A blocking write replaces this call's binding. Earlier NBAs
            // keep the value that was current when they were scheduled.
            const auto* target = lhs ? lhs : packedTaskBase(write->left());
            if (guarded || !target || (!lhs && write->isCompound()) ||
                (alternative && references.contains(&target->symbol)))
                return nullptr;
            if (const auto alias = references.find(&target->symbol); alias != references.end()) {
                if (!lhs || !instanceSignal(alias->second->symbol))
                    return nullptr;
                lhs = target = alias->second;
            }
            // Inputs are copies. Evaluate the RHS before shadowing the
            // call-site value, even when two formals share one actual.
            const bool shared = instanceSignal(target->symbol);
            if (shared && (level || singleUse || !target->type->isSimpleBitVector()))
                return nullptr;
            if (!shared && !locals.contains(&target->symbol) &&
                (!target->type->isSimpleBitVector() ||
                 !std::ranges::any_of(formals, [&](const auto* port) { return port == &target->symbol; })))
                return nullptr;
            if (write->isCompound())
                write = writtenOut(*write);
            const size_t before = expansion.expressions;
            auto* value = bind(bind, write->right(), 0, false, orderedRhs);
            if (!value && expansion.unresolvedFunction)
                return expansion.unknownWrite(write->right().sourceRange.start(), &target->symbol, "local");
            if (!value || !value->type->isEquivalent(*write->left().type))
                return nullptr;
            Local saved{value, before - expansion.expressions - 1};
            if (alternative) {
                const auto* alt = alternative->left().as_if<NamedValueExpression>();
                if (!alt)
                    alt = packedTaskBase(alternative->left());
                if (!alt || references.contains(&alt->symbol))
                    return nullptr;
                if (&alt->symbol != &target->symbol) {
                    // The guard and both RHS expressions observe the pre-branch bindings.
                    const auto start = expansion.expressions;
                    auto* other = bind(bind, alternative->right(), 0);
                    if (!other || !alternative->left().type->isEquivalent(*other->type))
                        return nullptr;
                    const Local next{other, start - expansion.expressions - 1};
                    if (!store(*target, *write, saved) || !store(*alt, *alternative, next))
                        return nullptr;
                    return nodes.emplace<EmptyStatement>(expr.sourceRange);
                }
            }
            if (!store(*target, *write, saved, alternative))
                return nullptr;
            return nodes.emplace<EmptyStatement>(expr.sourceRange);
        }
        auto* value = bind(bind, write->right(), 0, false, orderedRhs);
        if (!lhs || !instanceSignal(lhs->symbol))
            return nullptr;
        if (!value || (singleUse && uses != 1))
            return expansion.unknownWrite(write->right().sourceRange.start(), &lhs->symbol, "register");
        auto* copy = nodes.emplace<AssignmentExpression>(std::nullopt, true, *write->type,
                                                         const_cast<Expression&>(write->left()), *value, nullptr,
                                                         expr.sourceRange);
        return nodes.emplace<ExpressionStatement>(*copy, expr.sourceRange);
    };
    const Statement* body = nullptr;
    std::vector<Expression*> left, right;
    uint64_t width = 0;
    if (destination) {
        const auto before = expansion.expressions;
        auto* value = bind(bind, *call, 0, false, true);
        if (!value || !destination->type->isEquivalent(*value->type))
            return nullptr;
        if (const auto* named = destination->as_if<NamedValueExpression>())
            save(*named, {value});
        else if (const auto* base = packedTaskBase(*destination); base && locals.contains(&base->symbol)) {
            // The function itself wrote this word. Its return overwrites
            // only the selected bits after those writes have taken effect.
            parts[&base->symbol].push_back(
                {*constantBitSpan(*destination), {value, before - expansion.expressions - 1}});
            auto* word = reassemble(bind, *base, 0);
            if (!word)
                return nullptr;
            save(*base, {word});
        } else {
            // Preserve the exact destination. Other bits may have a
            // different writer and need no call-entry self dependency.
            left.push_back(const_cast<Expression*>(destination));
            right.push_back(value);
            width = destination->type->getBitWidth();
        }
    } else {
        body = expand(expand, sub->getBody(), false);
        if (!body || (effects.empty() && results.empty()))
            return body;
        // Snapshot every result before writing any actual. A later formal
        // may still refer to the caller's pre-call value of an earlier one.
        for (const auto& [port, actual] : results) {
            auto* formal = nodes.emplace<NamedValueExpression>(*port, expr.sourceRange);
            auto* value = reassemble(bind, *formal, 0);
            if (!value)
                return nullptr;
            left.push_back(const_cast<NamedValueExpression*>(actual));
            right.push_back(value);
            width += actual->type->getBitWidth();
        }
    }
    // Bound expressions refer to the call-entry state. Commit all blocking
    // results together so first = exchange(first) can still read old first.
    for (const auto* lhs : effects) {
        // Earlier reads already saw the body write. At return a formal
        // copied to the same actual replaces only that write's final value.
        if (copyTargets.contains(&lhs->symbol))
            continue;
        auto* value = parts.contains(&lhs->symbol) ? reassemble(bind, *lhs, 0) : locals.at(&lhs->symbol).value;
        if (!value)
            return nullptr;
        left.push_back(const_cast<NamedValueExpression*>(lhs));
        right.push_back(value);
        width += lhs->type->getBitWidth();
    }
    if (!width || width > slang::SVInt::MAX_BITS)
        return nullptr;
    auto joined = [&](const std::vector<Expression*>& items) -> Expression& {
        if (items.size() == 1)
            return *items.front();
        const auto& type = nodes.getType(slang::bitwidth_t(width), IntegralFlags::FourState);
        return *nodes.emplace<ConcatenationExpression>(type, nodes.copyFrom<Expression*>(items), expr.sourceRange);
    };
    auto& lhs = joined(left);
    auto* write = nodes.emplace<AssignmentExpression>(std::nullopt, false, *lhs.type, lhs, joined(right), nullptr,
                                                      expr.sourceRange);
    const auto* commit = nodes.emplace<ExpressionStatement>(*write, expr.sourceRange);
    if (destination)
        return commit;
    const Statement* steps[] = {body, commit};
    return nodes.emplace<StatementList>(nodes.copyFrom<const Statement*>(steps), expr.sourceRange);
}

} // namespace

static BoundTask boundTask(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    const auto* call = expr.as_if<CallExpression>();
    const Expression* destination = nullptr;
    if (const auto* assignment = expr.as_if<AssignmentExpression>()) {
        if (assignment->isNonBlocking() || assignment->isCompound() || assignment->timingControl ||
            assignment->isLValueArg())
            return {};
        call = assignment->right().as_if<CallExpression>();
        destination = &assignment->left();
        const auto* base = destination->as_if<NamedValueExpression>();
        if (!base)
            base = packedTaskBase(*destination);
        if (!base || !instanceSignal(base->symbol) || !destination->type->isSimpleBitVector())
            return {};
    }
    const auto* entry = call ? writingRoutine(*call, destination) : nullptr;
    // A call that names another scope is not expanded. Nor is a function
    // whose value is dropped.
    const auto* skipped =
        entry || !call || destination || call->isSystemCall() ? nullptr : std::get<0>(call->subroutine);
    auto writes = [](const SubroutineSymbol& sub) {
        std::set<const SubroutineSymbol*> seen;
        return writesSignals(sub, seen);
    };
    auto writingArgument = [&]() -> const Expression* {
        const auto args = call->arguments();
        const auto it = std::ranges::find_if(args, [](const auto* arg) { return callsWriter(*arg); });
        return it == args.end() ? nullptr : *it;
    };
    if (!entry && (!skipped || (!writes(*skipped) && !writingArgument())))
        return {};
    // Nested substitutions depend on the caller's bindings and remaining budget.
    if (g_subroutine_cache)
        if (auto it = g_subroutine_cache->task_writes.find(&expr); it != g_subroutine_cache->task_writes.end())
            return it->second;

    TaskExpansion expansion;
    BoundTask result;
    if (entry)
        result.body = expandTask(*call, expansion, 0, destination);
    else
        entry = skipped;
    // Any other stop has already recorded its cause.
    if (!result.body) {
        if (writes(*entry))
            expansion.stop("unsupported", 0, expansion.visiting ? expansion.visiting : entry->location);
        else if (const auto* arg = writingArgument())
            expansion.stop("unsupported", 0, arg->sourceRange.start());
    }
    // The paths of the task are complete, but not those of the function in its argument.
    result.opaque = result.body && expansion.opaque;
    if (result.opaque)
        expansion.stop("unsupported", 0, expansion.opaque->sourceRange.start());
    if (result.body && !expansion.substituted.empty()) {
        auto& nodes = entry->getParentScope()->getCompilation();
        result.used = nodes.copyFrom<const ValueSymbol*>(expansion.substituted);
    }
    if (g_subroutine_cache) {
        g_subroutine_cache->task_writes.emplace(&expr, result);
        if (!destination && (!result.body || expansion.opaque) && expansion.kind)
            g_subroutine_cache->task_limits.push_back(
                {entry->getHierarchicalPath(), expansion.kind, expansion.limit, expr.sourceRange.start(),
                 expansion.stopped_at, expansion.stopped_signal ? expansion.stopped_signal->getHierarchicalPath() : "",
                 std::move(expansion.unresolvedFunction)});
    }
    return result;
}

static bool isConstantChoice(const slang::ast::ConditionalStatement& stmt) {
    const auto* value = stmt.conditions.size() == 1 && !stmt.conditions.front().pattern
                            ? stmt.conditions.front().expr->getConstant()
                            : nullptr;
    return value && (value->isTrue() || value->isFalse());
}

std::vector<const slang::ast::Statement*> liveArms(const slang::ast::ConditionalStatement& stmt) {
    std::vector<const slang::ast::Statement*> arms;
    const bool constant = isConstantChoice(stmt);
    const bool taken = constant && stmt.conditions.front().expr->getConstant()->isTrue();
    if (!constant || taken)
        arms.push_back(&stmt.ifTrue);
    if (stmt.ifFalse && !taken)
        arms.push_back(stmt.ifFalse);
    return arms;
}

const slang::ast::SubroutineSymbol* staticOwner(const slang::ast::Symbol& symbol) {
    using namespace slang::ast;
    const auto* local = symbol.as_if<VariableSymbol>();
    const auto* scope = symbol.getParentScope();
    while (scope && scope->asSymbol().kind == SymbolKind::StatementBlock)
        scope = scope->asSymbol().getParentScope();
    const auto* sub = scope ? scope->asSymbol().as_if<SubroutineSymbol>() : nullptr;
    if (!local || !sub || local->lifetime != VariableLifetime::Static)
        return nullptr;
    BodySummary uncached;
    const auto& written = summaryOf(*sub, uncached).written;
    return symbol.kind == SymbolKind::FormalArgument || std::ranges::find(written, local) != written.end() ? sub
                                                                                                           : nullptr;
}

namespace {

class LostEffects : public slang::ast::ASTVisitor<LostEffects, true, true> {
public:
    std::vector<std::pair<TaskLimit, std::string>> found; // with the called routine

    void handle(const slang::ast::ProceduralBlockSymbol& block) {
        using BK = slang::ast::ProceduralBlockKind;
        block_ = &block;
        if (block.procedureKind != BK::Initial && block.procedureKind != BK::Final)
            visitDefault(block);
    }
    void handle(const slang::ast::GenerateBlockSymbol& block) {
        if (!block.isUninstantiated)
            visitDefault(block);
    }
    void handle(const slang::ast::SubroutineSymbol&) {} // its effects belong to the calls
    void handle(const slang::ast::VariableSymbol&) {}   // an initial value is no clocked write
    void handle(const slang::ast::VariableDeclStatement& stmt) {
        const auto* init = stmt.symbol.getInitializer();
        if (init && stmt.symbol.lifetime == slang::ast::VariableLifetime::Automatic)
            init->visit(*this);
    }
    void handle(const slang::ast::ClassType&) {}
    // The CDC analysis does not enter a checker. Only one that drives a signal outside of it matters.
    void handle(const slang::ast::CheckerInstanceSymbol& checker) {
        using namespace slang::ast;
        bool drives = false;
        auto outside = [&](const Expression& target) {
            const auto list = targetList(target);
            auto parts = list.parts;
            if (parts.empty())
                parts.push_back(&target);
            for (const auto* part : parts) {
                const auto* symbol = part ? writtenVariable(*part) : nullptr;
                drives |= symbol && instanceSignal(*symbol);
            }
        };
        for (const auto& port : checker.getPortConnections())
            if (const auto* formal = port.formal.as_if<FormalArgumentSymbol>();
                formal && formal->direction != ArgumentDirection::In)
                if (const auto* actual = std::get_if<const Expression*>(&port.actual); actual && *actual) {
                    const auto* assign = (*actual)->as_if<AssignmentExpression>();
                    outside(assign ? assign->left() : **actual);
                }
        checker.body.visit(makeVisitor(
            [&](auto& visitor, const AssignmentExpression& assign) {
                outside(assign.left());
                visitor.visitDefault(assign);
            },
            [&](auto& visitor, const CallExpression& call) {
                std::set<const SubroutineSymbol*> seen;
                drives |= !call.isSystemCall() && writesSignals(*std::get<0>(call.subroutine), seen);
                visitor.visitDefault(call);
            },
            [&](auto& visitor, const GenerateBlockSymbol& block) {
                if (!block.isUninstantiated)
                    visitor.visitDefault(block);
            }));
        // One row also stands for the checkers inside.
        if (drives)
            add(checker, "checker", checker.location, "");
        else
            visitDefault(checker);
    }
    void handle(const slang::ast::ConcurrentAssertionStatement&) {}
    void handle(const slang::ast::ImmediateAssertionStatement& stmt) {
        const bool outer = std::exchange(observed_, true);
        stmt.cond.visit(*this);
        observed_ = outer;
        if (stmt.ifTrue)
            stmt.ifTrue->visit(*this);
        if (stmt.ifFalse)
            stmt.ifFalse->visit(*this);
    }
    void handle(const slang::ast::ConditionalStatement& stmt) {
        if (!isConstantChoice(stmt))
            return visitDefault(stmt);
        for (const auto* arm : liveArms(stmt))
            arm->visit(*this);
    }
    void handle(const slang::ast::CaseStatement& stmt) {
        slang::ast::EvalContext eval(*block_);
        const auto [taken, known] = stmt.getKnownBranch(eval);
        if (!known)
            visitDefault(stmt);
        else if (taken)
            taken->visit(*this);
    }
    void handle(const slang::ast::ConditionalExpression& choice) {
        if (const auto* side = choice.knownSide())
            side->visit(*this);
        else
            visitDefault(choice);
    }
    void handle(const slang::ast::ExpressionStatement& stmt) {
        const auto task = boundTask(stmt.expr);
        const auto* call = stmt.expr.as_if<slang::ast::CallExpression>();
        statement_ = call;
        // boundTask() has a limit for a call statement that it does not expand, but not for `r = f(p);`.
        const bool outer = std::exchange(covered_, call ? !call->isSystemCall() : task.body && !task.opaque);
        const bool observed = std::exchange(observed_, call && call->isSystemCall());
        visitDefault(stmt);
        covered_ = outer;
        observed_ = observed;
    }
    void handle(const slang::ast::AssignmentExpression& assign) {
        if (assign.isCompound())
            assign.left().visit(*this);
        else
            BodySummarizer::visitWriteIndices(assign.left(), *this);
        assign.right().visit(*this);
    }
    void handle(const slang::ast::CallExpression& call) {
        const auto* sub = call.isSystemCall() ? nullptr : std::get<0>(call.subroutine);
        std::set<const slang::ast::SubroutineSymbol*> writers, readers;
        // The output of a system call is only followed in a statement of its own.
        const bool writes = hasOutput(call) || (sub && writesSignals(*sub, writers));
        const bool lost =
            writes && !covered_ && (sub ? !g_subroutine_cache->task_writes.contains(&call) : &call != statement_);
        const auto at = call.sourceRange.start();
        bool hidden = false;
        const bool followed = sub && !observed_ && followsOutputs(call);
        if (sub && !observed_)
            anySummary(*sub, readers, [&](const auto& reader, const BodySummary& summary) {
                hidden |= !(followed && &reader == sub) && hiddenRead(reader, summary);
                for (const auto& read : summary.reads)
                    if (const auto* value = read.base->template as_if<slang::ast::HierarchicalValueExpression>())
                        if (const auto* owner = staticOwner(value->symbol); owner && owner != &reader)
                            add(*owner, "local_value", at, value->symbol.getHierarchicalPath(), sub);
                return false;
            });
        // Nothing gets what a statement reads that only calls a routine without outputs or writes.
        if (sub && (lost || (hidden && (writes || &call != statement_))))
            add(*sub, "unsupported", at, "", sub);
        else if (lost)
            add(std::string(call.getSubroutineName()), "unsupported", at, "");
        const bool outer = std::exchange(covered_, covered_ || lost);
        for (const auto* arg : callReads(call))
            if (arg)
                arg->visit(*this);
        covered_ = outer;
    }
    void handle(const slang::ast::HierarchicalValueExpression& value) {
        if (const auto* owner = observed_ ? nullptr : staticOwner(value.symbol))
            add(*owner, "local_value", value.sourceRange.start(), value.symbol.getHierarchicalPath());
    }

private:
    // Whether the analysis of output arguments has all that they read, except in a nested call.
    static bool followsOutputs(const slang::ast::CallExpression& call) {
        const CallOutputs outputs(call);
        const auto actuals = call.arguments();
        bool any = false;
        for (size_t i = 0; i < actuals.size(); ++i) {
            const auto* output = actuals[i] ? actuals[i]->as_if<slang::ast::AssignmentExpression>() : nullptr;
            if (!output || !output->isLValueArg())
                continue;
            if (!outputs.values(i) && !outputs.signals(i))
                return false;
            any = true;
        }
        return any;
    }
    // subroutineReads() does not follow the signals that a routine of a package, class or virtual interface reads.
    static bool hiddenRead(const slang::ast::SubroutineSymbol& sub, const BodySummary& summary) {
        return !instanceSubroutine(sub) && std::ranges::any_of(summary.reads, [](const auto& read) {
            const auto* value = read.base->template as_if<slang::ast::ValueExpressionBase>();
            using SK = slang::ast::SymbolKind;
            const auto kind = value ? value->symbol.kind : SK::Parameter;
            return (kind == SK::Variable || kind == SK::Net) && instanceSignal(value->symbol);
        });
    }
    // Every instance of a module reads the same static local.
    void add(const slang::ast::Symbol& sub, const char* kind, slang::SourceLocation at, std::string signal,
             const slang::ast::SubroutineSymbol* called = nullptr) {
        add(sub.getHierarchicalPath(), kind, at, std::move(signal), called);
    }
    void add(std::string task, const char* kind, slang::SourceLocation at, std::string signal,
             const slang::ast::SubroutineSymbol* called = nullptr) {
        if (added_.emplace(task, kind, at, signal).second)
            found.push_back({{std::move(task), kind, 0, at, at, std::move(signal), {}},
                             called ? called->getHierarchicalPath() : std::string()});
    }
    std::set<std::tuple<std::string, std::string, slang::SourceLocation, std::string>> added_;
    const slang::ast::ProceduralBlockSymbol* block_ = nullptr;
    const slang::ast::CallExpression* statement_ = nullptr; // the call that is the whole statement
    bool covered_ = false;
    bool observed_ = false; // the value only goes to an assertion or a system task
};

} // namespace

void SubroutineReadsCache::noteLostEffects(const slang::ast::RootSymbol& root) {
    LostEffects lost;
    for (const auto* top : root.topInstances) // the root also has an instance of each unused module
        if (top)
            top->visit(lost);
    std::set<std::pair<slang::SourceLocation, std::string>> limited; // the call statements with a limit already
    for (const auto& limit : data_->task_limits)
        limited.emplace(limit.call, limit.task);
    for (auto& [limit, called] : lost.found)
        if (!limited.contains({limit.call, called}))
            data_->task_limits.push_back(std::move(limit));
}

std::vector<CallWrite> writtenByCalls(const slang::ast::Statement& stmt, bool lost) {
    using namespace slang::ast;
    std::vector<CallWrite> written;
    std::set<const SubroutineSymbol*> seen;
    stmt.visit(makeVisitor(
        [&](auto& visitor, const ExpressionStatement& run) {
            const auto task = lost ? boundTask(run.expr) : BoundTask{};
            if (!task.body || task.opaque)
                visitor.visitDefault(run);
        },
        [&](auto& visitor, const VariableDeclStatement& declaration) { visitInitializer(declaration, visitor); },
        [&](auto& visitor, const CallExpression& call) {
            if (!call.isSystemCall()) {
                const auto& sub = *std::get<0>(call.subroutine);
                anySummary(sub, seen, [&](const auto&, const BodySummary& summary) {
                    for (const auto* symbol : summary.written)
                        written.push_back({symbol, nullptr});
                    return false;
                });
                const auto formals = sub.getArguments();
                for (size_t i = 0; i < formals.size() && i < call.arguments().size(); ++i) {
                    if (!canWrite(*formals[i]) || !call.arguments()[i])
                        continue;
                    // A `ref` that the body only reads. The method of a derived class could write it.
                    BodySummary uncached;
                    const auto& changed = summaryOf(sub, uncached).written;
                    if (formals[i]->direction == ArgumentDirection::Ref && !sub.isVirtual() &&
                        !sub.flags.has(MethodFlags::InterfaceExtern) &&
                        std::ranges::find(changed, formals[i]) == changed.end())
                        continue;
                    const auto* assign = call.arguments()[i]->template as_if<AssignmentExpression>();
                    const auto& actual = assign ? assign->left() : *call.arguments()[i];
                    const auto list = targetList(actual);
                    for (const auto* part : list.parts)
                        if (part)
                            written.push_back({writtenVariable(*part), part});
                    if (list.parts.empty())
                        written.push_back({writtenVariable(actual), &actual});
                }
            }
            visitor.visitDefault(call);
        }));
    return written;
}

const slang::ast::Statement* taskRegisterWrites(const slang::ast::Expression& expr) {
    return boundTask(expr).body;
}

const slang::ast::Statement& calledBody(const slang::ast::Statement& stmt) {
    using namespace slang::ast;
    const auto* inner = &stmt;
    while (const auto* block = inner->as_if<BlockStatement>())
        inner = &block->body;
    const auto* run = inner->as_if<ExpressionStatement>();
    const auto* body = run && run->expr.kind == ExpressionKind::Call ? taskRegisterWrites(run->expr) : nullptr;
    return body ? *body : stmt;
}

const slang::ast::AssignmentExpression* taskRegisterCopy(const slang::ast::Expression& expr) {
    if (expr.kind != slang::ast::ExpressionKind::Call)
        return nullptr;
    const auto* body = taskRegisterWrites(expr);
    const auto* stmt = body ? body->as_if<slang::ast::ExpressionStatement>() : nullptr;
    const auto* write = stmt ? stmt->expr.as_if<slang::ast::AssignmentExpression>() : nullptr;
    return write && write->isNonBlocking() ? write : nullptr;
}

std::vector<const slang::ast::AssignmentExpression*>
assignmentsIn(const slang::ast::Expression& expr, std::vector<std::vector<const slang::ast::Expression*>>* guards) {
    using namespace slang::ast;
    std::vector<const AssignmentExpression*> found;
    std::vector<const Expression*> deciding;
    auto push = [&](const AssignmentExpression& write) {
        found.push_back(&write);
        if (guards)
            guards->push_back(deciding);
    };
    auto add = [&](auto& self, const auto& e) {
        self.visitDefault(e);
        if (const auto* write = assignmentOf(e); write && !write->isLValueArg())
            push(*write);
    };
    auto visitor = makeVisitor([&](auto& self, const AssignmentExpression& e) { add(self, e); },
                               [&](auto& self, const UnaryExpression& e) { add(self, e); },
                               [&](auto& self, const BinaryExpression& e) {
                                   e.left().visit(self);
                                   const bool skips = OpInfo::isShortCircuit(e.op);
                                   if (skips)
                                       deciding.push_back(&e.left());
                                   e.right().visit(self);
                                   if (skips)
                                       deciding.pop_back();
                               },
                               [&](auto& self, const ConditionalExpression& e) {
                                   const auto outer = deciding.size();
                                   for (const auto& condition : e.conditions) {
                                       condition.expr->visit(self);
                                       deciding.push_back(condition.expr);
                                   }
                                   e.left().visit(self);
                                   e.right().visit(self);
                                   deciding.resize(outer);
                               });
    expr.visit(visitor);
    if (const auto* copy = taskRegisterCopy(expr))
        push(*copy);
    return found;
}

// The variables that count the passes of a loop. An initializer of several variables at once leaves a null.
std::vector<const slang::ast::ValueSymbol*> loopCounters(const slang::ast::Statement& stmt) {
    using namespace slang::ast;
    std::vector<const ValueSymbol*> counters;
    if (const auto* all = stmt.as_if<ForeachLoopStatement>()) {
        for (const auto& dim : all->loopDims)
            if (dim.loopVar)
                counters.push_back(dim.loopVar);
    } else if (const auto* loop = stmt.as_if<ForLoopStatement>()) {
        counters.assign(loop->loopVars.begin(), loop->loopVars.end());
        for (const auto* init : loop->initializers)
            if (const auto* assign = init->as_if<AssignmentExpression>())
                counters.push_back(writtenVariable(assign->left()));
    }
    return counters;
}

// Whether the body of a loop, or a routine that it calls, writes one of these counters.
static bool movesCounter(const slang::ast::Statement& stmt,
                         const std::vector<const slang::ast::ValueSymbol*>& counters) {
    using namespace slang::ast;
    const auto* body = counters.empty() ? nullptr : loopBody(stmt);
    if (!body)
        return false;
    bool moved = false;
    auto check = [&](const Expression& target) {
        const auto list = targetList(target);
        for (const auto* part : list.parts.empty() ? std::vector{&target} : list.parts)
            moved |= part && std::ranges::find(counters, writtenVariable(*part)) != counters.end();
    };
    body->visit(makeVisitor(
        [&](auto& self, const AssignmentExpression& e) {
            check(e.left());
            self.visitDefault(e);
        },
        [&](auto& self, const UnaryExpression& e) {
            if (OpInfo::isLValue(e.op))
                check(e.operand());
            self.visitDefault(e);
        },
        [&](auto& self, const VariableDeclStatement& declaration) { visitInitializer(declaration, self); }));
    return moved || std::ranges::any_of(writtenByCalls(*body, false), [&](const CallWrite& write) {
               return std::ranges::find(counters, write.symbol) != counters.end();
           });
}

std::vector<const slang::ast::Expression*> loopLimits(const slang::ast::Statement& stmt) {
    using namespace slang::ast;
    std::vector<const Expression*> limits;
    if (const auto* loop = stmt.as_if<ForLoopStatement>()) {
        for (const auto* counter : loop->loopVars)
            limits.push_back(counter->getInitializer());
        limits.insert(limits.end(), loop->initializers.begin(), loop->initializers.end());
        limits.push_back(loop->stopExpr);
        limits.insert(limits.end(), loop->steps.begin(), loop->steps.end());
    } else if (const auto* repeat = stmt.as_if<RepeatLoopStatement>())
        limits.push_back(&repeat->count);
    else if (const auto* loop = stmt.as_if<WhileLoopStatement>())
        limits.push_back(&loop->cond);
    else if (const auto* loop = stmt.as_if<DoWhileLoopStatement>())
        limits.push_back(&loop->cond);
    auto counters = loopCounters(stmt);
    // `if (a) i = 4;` makes `a` a part of the limit.
    std::optional<bool> known;
    if (g_subroutine_cache)
        if (const auto it = g_subroutine_cache->moved_counters.find(&stmt);
            it != g_subroutine_cache->moved_counters.end())
            known = it->second;
    const bool moves = known ? *known : movesCounter(stmt, counters);
    if (g_subroutine_cache && !known)
        g_subroutine_cache->moved_counters.emplace(&stmt, moves);
    if (moves)
        counters.clear();
    std::erase_if(limits, [&](const Expression* limit) {
        return !limit || std::ranges::all_of(variablesIn({nullptr, {}, {limit}}), [&](const ValueSymbol* read) {
            return std::ranges::find(counters, read) != counters.end();
        });
    });
    return limits;
}

// Whether a loop gets to its body, with these writes, at most once, as one over the lanes of a module
// with a single lane does. Only for the loops that count.
static bool runsOnce(const slang::ast::Statement& stmt, std::span<const AssignInfo> writes) {
    using namespace slang::ast;
    if (const auto* all = stmt.as_if<ForeachLoopStatement>())
        return std::ranges::all_of(
            all->loopDims, [](const auto& dim) { return !dim.loopVar || (dim.range && dim.range->width() == 1); });
    const auto* loop = stmt.as_if<ForLoopStatement>();
    const auto counters = loopCounters(stmt);
    if (!loop || !loop->stopExpr || counters.empty() || !counters.front() ||
        std::ranges::any_of(writes, [&](const AssignInfo& write) {
            return write.target && std::ranges::find(counters, writtenVariable(*write.target)) != counters.end();
        }))
        return false;
    EvalContext eval(*counters.front());
    eval.pushEmptyFrame();
    auto start = [&](const ValueSymbol* counter, const Expression* value) {
        auto first = value ? value->eval(eval) : slang::ConstantValue();
        return counter && first && eval.createLocal(counter, std::move(first));
    };
    for (const auto* counter : loop->loopVars)
        if (!start(counter, counter->getInitializer()))
            return false;
    for (const auto* init : loop->initializers)
        if (const auto* assign = init->as_if<AssignmentExpression>();
            !assign || !start(namedSignal(assign->left()), &assign->right()))
            return false;
    return std::ranges::all_of(loop->steps, [&](const auto* step) { return bool(step->eval(eval)); }) &&
           loop->stopExpr->eval(eval).isFalse();
}

// The block that a `disable` ends.
static const slang::ast::Symbol* disabledBlock(const AssignInfo& entry) {
    const auto* jump = entry.target ? nullptr : entry.statement->as_if<slang::ast::DisableStatement>();
    return jump ? jump->target.getSymbolReference() : nullptr;
}

// Whether two entries of one pass exclude each other, because a choice takes another branch for each.
static bool otherBranch(const AssignInfo& a, const AssignInfo& b) {
    return std::ranges::any_of(a.path, [&](const BlockStep& step) {
        return step.arm && std::ranges::any_of(b.path, [&](const BlockStep& other) {
                   return other.statement == step.statement && other.arm != step.arm;
               });
    });
}

// The conditions of the jumps in these entries of a loop or block decide whether the writes and jumps after them
// happen. If the loop repeats, one that leaves it also skips the later passes, so that it and the jumps that can
// skip it decide about the whole loop. For a block, only the jumps that end it count. A `continue` of `loop` goes on
// with its step.
static void applyJumps(std::span<AssignInfo> entries, bool repeats, const slang::ast::Symbol* block = nullptr,
                       const slang::ast::Statement* loop = nullptr) {
    struct Jump {
        size_t at;
        std::vector<const slang::ast::Expression*> conditions;
        bool whole;
    };
    std::vector<Jump> jumps;
    for (size_t i = 0; i < entries.size(); ++i)
        if (!entries[i].target && (!block || disabledBlock(entries[i]) == block)) {
            auto conditions = entries[i].guards;
            // Those of the jump before it go to the same entries already.
            if (const auto* last = jumps.empty() ? nullptr : &entries[jumps.back().at];
                last && !otherBranch(*last, entries[i])) {
                const std::unordered_set<const slang::ast::Expression*> known(last->guards.begin(), last->guards.end());
                std::erase_if(conditions, [&](const auto* condition) { return known.contains(condition); });
            }
            jumps.emplace_back(i, std::move(conditions),
                               repeats && entries[i].statement->kind != slang::ast::StatementKind::Continue);
        }
    for (size_t j = jumps.size(); repeats && j-- > 0;)
        jumps[j].whole = std::any_of(jumps.begin() + j, jumps.end(), [&](const Jump& later) {
            return later.whole && !otherBranch(entries[jumps[j].at], entries[later.at]);
        });
    for (size_t i = 0; !jumps.empty() && i < entries.size(); ++i) {
        std::unordered_set<const slang::ast::Expression*> known(entries[i].guards.begin(), entries[i].guards.end());
        for (const auto& jump : jumps)
            if (const bool after = jump.at < i && !otherBranch(entries[jump.at], entries[i]) &&
                                   !(entries[i].header == AssignInfo::Header::Step && entries[i].statement == loop &&
                                     entries[jump.at].statement->kind == slang::ast::StatementKind::Continue);
                after || jump.whole) {
                entries[i].skippable |= after;
                for (const auto* condition : jump.conditions)
                    if (known.insert(condition).second) {
                        entries[i].guards.push_back(condition);
                        entries[i].jumps.push_back(condition);
                        entries[i].skippable = true;
                    }
            }
    }
}

// What ends a loop early decides the value that its counter has after it. Gives those conditions to the later writes
// that read this value, until the counter is set again.
static void passCounters(std::span<AssignInfo> entries) {
    using namespace slang::ast;
    if (std::ranges::none_of(entries, [](const auto& entry) { return entry.header == AssignInfo::Header::Step; }))
        return;
    std::unordered_map<const Expression*, std::unordered_set<const ValueSymbol*>> known;
    auto reads = [&](const Expression* expr, const ValueSymbol* counter) {
        const auto [it, added] = known.try_emplace(expr);
        if (added)
            for (const auto* symbol : variablesIn({nullptr, {}, {expr}}))
                it->second.insert(symbol);
        return it->second.contains(counter);
    };
    struct Reader {
        std::vector<const Expression*> own; // the value and the indices
        size_t guards;                      // without those from here
        const ValueSymbol* sets;            // the counter that it always sets
        std::unordered_set<const Expression*> conditions;
    };
    std::vector<Reader> readers;
    for (const auto& entry : entries) {
        auto& reader = readers.emplace_back(Reader{{}, entry.guards.size(), nullptr, {}});
        reader.conditions.insert(entry.guards.begin(), entry.guards.end());
        if (!entry.target)
            continue;
        reader.own = indicesOf(*entry.target);
        reader.own.push_back(entry.value);
        if (entry.target->kind == ExpressionKind::NamedValue && !entry.skippable && !entry.body_guards &&
            !entry.assignment->isNonBlocking())
            reader.sets = writtenVariable(*entry.target);
    }
    // The conditions of the branches around an entry, which are read before it. With `once`, only those that no loop
    // reads again.
    using Conditions = std::unordered_set<const Expression*>;
    auto around = [](const AssignInfo& entry, bool once) {
        Conditions conditions;
        for (size_t i = entry.path.size(); i-- > 0 && !(once && entry.path[i].repeats);)
            if (entry.path[i].arm)
                for (const auto* condition : conditionsOf(entry, i).expressions)
                    conditions.insert(condition);
        return conditions;
    };
    struct Setter {
        const std::vector<BlockStep>* path;
        Conditions before;
    };
    for (size_t at = 0; at < entries.size(); ++at) {
        const auto& step = entries[at];
        if (step.header != AssignInfo::Header::Step || step.guards.empty())
            continue;
        const auto* counter = writtenVariable(*step.target);
        const auto before = around(step, true);
        std::vector<Setter> setters;
        for (size_t i = at + 1; i < entries.size(); ++i) {
            auto& later = entries[i];
            auto& reader = readers[i];
            auto read = [&](const Expression* expr) { return reads(expr, counter); };
            const auto end = later.guards.begin() + reader.guards;
            const bool value = later.target && std::ranges::any_of(reader.own, read);
            const bool guard = later.target && std::any_of(later.guards.begin(), end, [&](const auto* condition) {
                                   return !before.contains(condition) && read(condition);
                               });
            if ((!value && !guard && reader.sets != counter) || otherBranch(step, later))
                continue;
            std::vector<const Setter*> hiding;
            for (const auto& setter : setters)
                if (std::ranges::all_of(*setter.path, [&](const BlockStep& outer) {
                        return std::ranges::find(later.path, outer) != later.path.end();
                    }))
                    hiding.push_back(&setter);
            // A condition around the write that sets the counter again was read before that write.
            const bool uses = hiding.empty()
                                  ? value || guard
                                  : guard && std::any_of(later.guards.begin(), end, [&](const auto* condition) {
                                        return !before.contains(condition) && read(condition) &&
                                               std::ranges::all_of(hiding, [&](const Setter* setter) {
                                                   return setter->before.contains(condition);
                                               });
                                    });
            if (uses) {
                later.reads_counter = true;
                for (const auto* condition : step.guards)
                    if (reader.conditions.insert(condition).second)
                        later.guards.push_back(condition);
            }
            if (reader.sets == counter && hiding.empty()) {
                setters.push_back({&later.path, around(later, false)});
                if (later.path.empty())
                    break;
            }
        }
    }
}

// Adds a `break` or a similar statement as an entry without a target, so that it gets a path and conditions.
static void collect(const slang::ast::Statement& stmt, std::vector<AssignInfo>& assignments, bool headers) {
    const auto start = assignments.size();
    auto assign = [&](const slang::ast::AssignmentExpression& assignment) {
        splitAssignmentTargets(assignment,
                               [&](std::string lhs_name, std::vector<std::string> rhs_signals,
                                   const slang::ast::Expression& target, const slang::ast::Expression* rhs) {
                                   AssignInfo info;
                                   info.lhs_name = std::move(lhs_name);
                                   info.rhs_signals = std::move(rhs_signals);
                                   info.target = &target;
                                   info.assignment = &assignment;
                                   info.value = rhs ? rhs : &assignment.right();
                                   info.statement = &stmt;
                                   assignments.push_back(std::move(info));
                               });
    };
    // `outer` decides whether the expression is evaluated.
    auto assignIn = [&](const slang::ast::Expression& expr, std::span<const slang::ast::Expression* const> outer = {}) {
        std::vector<std::vector<const slang::ast::Expression*>> guards;
        const auto writes = assignmentsIn(expr, &guards);
        for (auto& own : guards)
            own.insert(own.end(), outer.begin(), outer.end());
        for (size_t i = 0; i < writes.size(); ++i) {
            const auto first = assignments.size();
            assign(*writes[i]);
            for (auto& write : std::span(assignments).subspan(first)) {
                write.guards = guards[i];
                write.skippable = !guards[i].empty();
            }
        }
    };
    // slang has no assignment for an initializer, and takes operands that are not const.
    auto initialize = [&](const slang::ast::VariableSymbol& symbol, const slang::ast::Expression& init) {
        auto& nodes = symbol.getParentScope()->getCompilation();
        auto& target = *nodes.emplace<slang::ast::NamedValueExpression>(symbol, stmt.sourceRange);
        assign(*nodes.emplace<slang::ast::AssignmentExpression>(std::nullopt, false, symbol.getType(), target,
                                                                const_cast<slang::ast::Expression&>(init), nullptr,
                                                                stmt.sourceRange));
    };
    switch (stmt.kind) {
    case slang::ast::StatementKind::VariableDeclaration: {
        const auto& symbol = stmt.as<slang::ast::VariableDeclStatement>().symbol;
        const auto* init = symbol.getInitializer();
        // The header of a loop declares its counters in statements like this one: see loopLimits().
        const auto* parent = symbol.getSyntax() ? symbol.getSyntax()->parent : nullptr;
        if (!init || symbol.lifetime != slang::ast::VariableLifetime::Automatic ||
            (parent && parent->kind == slang::syntax::SyntaxKind::ForVariableDeclaration))
            break;
        if (headers)
            assignIn(*init);
        initialize(symbol, *init);
        break;
    }
    case slang::ast::StatementKind::ExpressionStatement: {
        auto& exprStmt = stmt.as<slang::ast::ExpressionStatement>();
        auto& expr = exprStmt.expr;
        if (const auto task = boundTask(expr); task.body) {
            collect(*task.body, assignments, headers);
            // A substituted read consumed the new value at this edge. It
            // must not create an additional dependency on the previous Q.
            if (!task.used.empty())
                for (auto& entry : std::span(assignments).subspan(start))
                    if (entry.target && !entry.assignment->isNonBlocking())
                        entry.used_in_call =
                            std::ranges::find(task.used, writtenVariable(*entry.target)) != task.used.end();
            return;
        }
        assignIn(expr);
        if (expr.kind == slang::ast::ExpressionKind::Call) {
            splitCallOutputs(expr.as<slang::ast::CallExpression>(),
                             [&](const slang::ast::AssignmentExpression& output, std::string lhs_name,
                                 std::vector<std::string> rhs_signals, const slang::ast::Expression& target,
                                 const slang::ast::Expression& value,
                                 std::span<const slang::ast::Expression* const> guards) {
                                 AssignInfo info;
                                 info.lhs_name = std::move(lhs_name);
                                 info.rhs_signals = std::move(rhs_signals);
                                 info.target = &target;
                                 info.assignment = &output;
                                 info.value = &value;
                                 info.guards.assign(guards.begin(), guards.end());
                                 info.body_guards = guards.size();
                                 info.statement = &stmt;
                                 assignments.push_back(std::move(info));
                             });
        }
        break;
    }
    case slang::ast::StatementKind::Timed: {
        auto& timed = stmt.as<slang::ast::TimedStatement>();
        collect(timed.stmt, assignments, headers);
        break;
    }
    case slang::ast::StatementKind::Block: {
        auto& block = stmt.as<slang::ast::BlockStatement>();
        collect(block.body, assignments, headers);
        if (const slang::ast::Symbol* name = block.blockSymbol) {
            applyJumps(std::span(assignments).subspan(start), false, name);
            const auto own = std::ranges::remove(assignments.begin() + start, assignments.end(), name, disabledBlock);
            assignments.erase(own.begin(), own.end());
        }
        break;
    }
    case slang::ast::StatementKind::List: {
        auto& list = stmt.as<slang::ast::StatementList>();
        size_t previous = 0;
        for (auto* child : list.list) {
            const size_t before = assignments.size();
            if (child)
                collect(*child, assignments, headers);
            const auto* expr = child ? child->as_if<slang::ast::ExpressionStatement>() : nullptr;
            const auto count = assignments.size() - before;
            const bool group = expr && count && count <= taskBudget().statements &&
                               (count == 1 || expr->expr.kind == slang::ast::ExpressionKind::Call);
            if (previous && group) {
                // The last unconditional NBA wins per register, even if a
                // task also schedules other registers. Keep blocking writes
                // in groups because another step may read their result.
                const auto middle = assignments.begin() + before;
                const auto stale = std::remove_if(middle - previous, middle, [&](const AssignInfo& earlier) {
                    if ((previous != 1 || count != 1) && !earlier.assignment->isNonBlocking())
                        return false;
                    return std::any_of(middle, assignments.end(),
                                       [&](const AssignInfo& later) { return replacesWrite(earlier, later); });
                });
                assignments.erase(stale, middle);
            }
            previous = group ? count : 0;
        }
        break;
    }
    case slang::ast::StatementKind::Conditional: {
        const auto& cond = stmt.as<slang::ast::ConditionalStatement>();
        if (isConstantChoice(cond)) {
            for (const auto* arm : liveArms(cond))
                collect(*arm, assignments, headers);
            break;
        }
        std::vector<const slang::ast::Expression*> earlier; // of `a &&& b`
        for (const auto& condition : cond.conditions) {
            assignIn(*condition.expr, earlier);
            earlier.push_back(condition.expr);
        }
        const auto first = assignments.size();
        collect(cond.ifTrue, assignments, headers);
        const auto middle = assignments.size();
        if (cond.ifFalse)
            collect(*cond.ifFalse, assignments, headers);
        for (size_t i = first; i < assignments.size(); ++i) {
            auto& write = assignments[i];
            write.outer_choice = &stmt;
            write.outer_arm = i < middle ? &cond.ifTrue : cond.ifFalse;
            write.path.push_back({write.outer_choice, write.outer_arm});
            for (const auto& condition : cond.conditions) {
                write.guards.push_back(condition.expr);
                if (i < middle && !condition.pattern)
                    write.required.push_back(condition.expr);
            }
        }
        break;
    }
    case slang::ast::StatementKind::Case: {
        const auto& cs = stmt.as<slang::ast::CaseStatement>();
        if (const auto taken = constantArm(cs)) {
            const auto first = assignments.size();
            if (*taken)
                collect(**taken, assignments, headers);
            for (auto& write : std::span(assignments).subspan(first))
                write.fixed_case |= std::ranges::all_of(write.path, [](const BlockStep& step) { return step.arm; });
            break;
        }
        assignIn(cs.expr);
        // Matching depends on the selector and preceding item expressions.
        auto guards = caseSelectors(cs);
        auto arm = [&](const slang::ast::Statement& branch) {
            const auto first = assignments.size();
            collect(branch, assignments, headers);
            for (size_t i = first; i < assignments.size(); ++i) {
                assignments[i].guards.insert(assignments[i].guards.end(), guards.begin(), guards.end());
                assignments[i].outer_choice = &stmt;
                assignments[i].outer_arm = &branch;
                assignments[i].path.push_back({&stmt, &branch});
            }
        };
        for (const auto& item : cs.items) {
            for (const auto* value : item.expressions)
                if (value && !value->getConstant()) {
                    assignIn(*value, value == cs.items[0].expressions[0] ? decltype(guards){} : guards);
                    guards.push_back(value);
                }
            arm(*item.stmt);
        }
        if (cs.defaultCase)
            arm(*cs.defaultCase);
        break;
    }
    case slang::ast::StatementKind::Break:
    case slang::ast::StatementKind::Continue:
    case slang::ast::StatementKind::Disable:
        assignments.emplace_back().statement = &stmt;
        break;
    default:
        if (const auto* body = loopBody(stmt)) {
            const auto* outside = headers ? nullptr : stmt.as_if<slang::ast::ForLoopStatement>();
            auto count = [&](const auto& parts, AssignInfo::Header header) {
                const auto first = assignments.size();
                for (const auto* part : parts)
                    assignIn(*part);
                for (auto& entry : std::span(assignments).subspan(first))
                    entry.header = header;
            };
            // Only a counter that is declared outside of the loop can be read after it.
            if (outside && outside->initializers.empty())
                outside = nullptr;
            if (outside)
                count(outside->initializers, AssignInfo::Header::Start);
            const auto start = assignments.size();
            collect(*body, assignments, headers);
            const bool repeats = !runsOnce(stmt, std::span(assignments).subspan(start));
            const auto limits = loopLimits(stmt);
            if (outside && (!limits.empty() ||
                            std::ranges::any_of(std::span(assignments).subspan(start), [](const AssignInfo& entry) {
                                return !entry.target && entry.statement->kind != slang::ast::StatementKind::Continue;
                            })))
                count(outside->steps, AssignInfo::Header::Step);
            if (headers) {
                const auto* loop = stmt.as_if<slang::ast::ForLoopStatement>();
                if (loop)
                    for (const auto* counter : loop->loopVars)
                        if (const auto* init = counter->getInitializer()) {
                            assignIn(*init);
                            initialize(*counter, *init);
                        }
                std::vector<const slang::ast::Expression*> parts;
                if (loop) {
                    parts.assign(loop->initializers.begin(), loop->initializers.end());
                    parts.insert(parts.end(), loop->steps.begin(), loop->steps.end());
                    parts.push_back(loop->stopExpr);
                } else
                    parts = loopLimits(stmt);
                for (const auto* part : parts)
                    if (part)
                        assignIn(*part);
            }
            applyJumps(std::span(assignments).subspan(start), repeats, nullptr, &stmt);
            // Those before this loop leave the loop around it.
            const auto own = std::ranges::remove_if(assignments.begin() + start, assignments.end(), [](const auto& e) {
                return !e.target && e.statement->kind != slang::ast::StatementKind::Disable;
            });
            assignments.erase(own.begin(), own.end());
            for (size_t i = start; i < assignments.size(); ++i) {
                auto& write = assignments[i];
                write.in_loop |= repeats;
                write.path.push_back({&stmt, nullptr, repeats});
                write.guards.insert(write.guards.end(), limits.begin(), limits.end());
            }
        }
        break;
    }
}

void collectAssignments(const slang::ast::Statement& stmt, std::vector<AssignInfo>& assignments, bool headers) {
    const auto start = assignments.size();
    collect(stmt, assignments, headers);
    applyJumps(std::span(assignments).subspan(start), false);
    passCounters(std::span(assignments).subspan(start));
    std::erase_if(assignments,
                  [](const AssignInfo& entry) { return !entry.target || entry.header != AssignInfo::Header::None; });
}

// The indices in a write target, each variable inside them being read.
std::vector<const slang::ast::Expression*> indicesOf(const slang::ast::Expression& target) {
    std::vector<const slang::ast::Expression*> indices;
    BodySummarizer::chainBase(target, indices);
    return indices;
}

BlockRead readBy(const AssignInfo& write) {
    BlockRead read{write.statement, write.path, indicesOf(*write.target)};
    // The arguments of a call show which variables its formal arguments stand for.
    const auto* call =
        write.assignment->isLValueArg() ? write.statement->as_if<slang::ast::ExpressionStatement>() : nullptr;
    read.expressions.push_back(call ? &call->expr : write.value);
    if (write.assignment->isCompound())
        read.expressions.push_back(write.target);
    return read;
}

BlockRead conditionsOf(const AssignInfo& write, size_t step) {
    using namespace slang::ast;
    const auto& choice = *write.path[step].statement;
    BlockRead read{&choice, std::span(write.path).subspan(step + 1), {}};
    if (const auto* cond = choice.as_if<ConditionalStatement>()) {
        for (const auto& condition : cond->conditions)
            read.expressions.push_back(condition.expr);
    } else if (const auto* select = choice.as_if<CaseStatement>()) {
        read.expressions.push_back(&select->expr);
        for (const auto& item : select->items)
            read.expressions.insert(read.expressions.end(), item.expressions.begin(), item.expressions.end());
    } else { // each pass of a loop reads them, so they are inside it
        read.path = std::span(write.path).subspan(step);
        read.expressions = loopLimits(choice);
    }
    return read;
}

// Whether each pass of the loops around a write takes a part of its variable that no other pass takes.
static bool takesOwnPart(const AssignInfo& write) {
    using namespace slang::ast;
    std::vector<const ValueSymbol*> counters, used;
    for (const auto& step : write.path)
        if (step.repeats) {
            const auto own = loopCounters(*step.statement);
            if (own.empty())
                return false;
            counters.insert(counters.end(), own.begin(), own.end());
        }
    auto constant = [](const Expression& e) { return variablesIn({nullptr, {}, {&e}}).empty(); };
    for (const auto* e = write.target;;) {
        if (const auto* element = e->as_if<ElementSelectExpression>()) {
            const auto* index = &element->selector().unwrapImplicitConversions();
            // `i + 1` and `7 - i` differ from pass to pass as `i` does.
            while (const auto* sum = index->as_if<BinaryExpression>()) {
                if ((sum->op != BinaryOperator::Add && sum->op != BinaryOperator::Subtract) ||
                    constant(sum->left()) == constant(sum->right()))
                    break;
                index = &(constant(sum->left()) ? sum->right() : sum->left()).unwrapImplicitConversions();
            }
            if (const auto* counter = index->as_if<NamedValueExpression>())
                used.push_back(&counter->symbol);
            e = &element->value();
        } else if (const auto* range = e->as_if<RangeSelectExpression>())
            e = &range->value();
        else if (const auto* member = e->as_if<MemberAccessExpression>())
            e = &member->value();
        else
            break;
    }
    return std::ranges::all_of(
        counters, [&](const ValueSymbol* counter) { return std::ranges::find(used, counter) != used.end(); });
}

std::vector<const slang::ast::ValueSymbol*> loopCounters(const AssignInfo& write) {
    std::vector<const slang::ast::ValueSymbol*> counters;
    for (const auto& step : write.path)
        if (!step.arm) {
            const auto own = loopCounters(*step.statement);
            counters.insert(counters.end(), own.begin(), own.end());
        }
    return counters;
}

// Whether nothing but the counters of the loops around a write decides which part it takes.
static bool takesKnownPart(const AssignInfo& write) {
    const auto counters = loopCounters(write);
    return std::ranges::all_of(variablesIn({nullptr, {}, indicesOf(*write.target)}),
                               [&](const auto* index) { return std::ranges::find(counters, index) != counters.end(); });
}

// Whether `read` takes nothing of the variable but the part that `write` names, and the same part
// if both are in one pass of the loops around them.
static bool readsOnlyPart(const AssignInfo& write, const BlockRead& read) {
    auto same = [&](const auto& part) { return part.isEquivalentTo(*write.target); };
    return !variablesIn(read, same).contains(writtenVariable(*write.target)) && takesKnownPart(write);
}

Reach reaches(const AssignInfo& write, const BlockRead& read) {
    if (write.statement == read.statement)
        return Reach::None;
    bool looped = false;
    auto theirs = read.path.rbegin();
    for (auto ours = write.path.rbegin(); ours != write.path.rend(); ++ours, ++theirs) {
        if (theirs == read.path.rend() || ours->statement != theirs->statement)
            return Reach::Some;
        if (ours->arm != theirs->arm) // another pass of a loop can take the other branch
            return looped ? Reach::Some : Reach::None;
        looped |= ours->repeats;
    }
    // `t ^= a` keeps the old value too. A call lists every value that it can leave in an output,
    // with its conditions.
    if (write.assignment->isCompound() || write.body_guards || write.skippable)
        return Reach::Some;
    // A modport can name a part of a signal, which is then not the variable itself.
    const auto* named = namedSignal(*write.target);
    return (named && named == writtenVariable(*write.target)) || readsOnlyPart(write, read) ? Reach::All : Reach::Some;
}

bool fillsPart(const AssignInfo& write, const BlockRead& read) {
    for (size_t i = 0; i < write.path.size(); ++i)
        if (write.path[i].arm ? std::ranges::find(read.path, write.path[i]) == read.path.end()
                              : !conditionsOf(write, i).expressions.empty())
            return false;
    return !write.assignment->isCompound() && !write.body_guards && !write.skippable && takesKnownPart(write) &&
           takesOwnPart(write);
}

// Whether a loop that repeats is around both.
static bool sharesLoop(const AssignInfo& write, const BlockRead& read) {
    return std::ranges::any_of(write.path, [&](const BlockStep& step) {
        return step.repeats && std::ranges::find(read.path, step) != read.path.end();
    });
}

bool reachesNextPass(const AssignInfo& write, const BlockRead& read) {
    return sharesLoop(write, read) && !(takesOwnPart(write) && readsOnlyPart(write, read));
}

const slang::ast::ValueSymbol* writtenVariable(const slang::ast::Expression& target) {
    const auto* part = modportValue(rootOf(target));
    return part ? writtenVariable(*part) : targetSignal(target);
}

bool isBlockLocal(const slang::ast::ValueSymbol& symbol) {
    const auto* scope = symbol.getParentScope();
    return scope && scope->asSymbol().kind == slang::ast::SymbolKind::StatementBlock;
}

// Reads can use disjoint slices of a word. Only a bit read before its
// first definite store can require a value from the previous clock edge.
static bool filledBeforeRead(const slang::ast::ValueSymbol& symbol, std::span<const AssignInfo* const> stores,
                             const BlockRead& read) {
    using EK = slang::ast::ExpressionKind;
    if (stores.empty() || !symbol.getType().isSimpleBitVector())
        return false;
    auto part = [&](const slang::ast::Expression& e) -> std::optional<slang::ConstantRange> {
        if ((e.kind != EK::ElementSelect && e.kind != EK::RangeSelect) || namedSignal(selectedBase(e)) != &symbol)
            return std::nullopt;
        return selectedIndices(e, selectedBase(e));
    };
    std::vector<slang::ConstantRange> spans;
    for (const auto* store : stores) {
        if (store->statement == read.statement || store->in_loop || store->assignment->isNonBlocking() ||
            store->assignment->timingControl || !fillsPart(*store, read))
            continue;
        if (const auto span = part(*store->target))
            spans.push_back(*span);
    }
    if (spans.empty())
        return false;
    std::ranges::sort(spans, {}, &slang::ConstantRange::lower);
    size_t count = 0;
    for (const auto span : spans) {
        if (count && span.lower() <= int64_t(spans[count - 1].upper()) + 1) {
            auto& last = spans[count - 1];
            last = {last.lower(), std::max(last.upper(), span.upper())};
        } else
            spans[count++] = span;
    }
    spans.resize(count);
    if (spans.front().width() == symbol.getType().getBitWidth())
        return true;
    auto covered = [&](const auto& select) {
        const auto need = part(select);
        return need && std::ranges::any_of(spans, [&](auto span) { return span.contains(*need); });
    };
    return !variablesIn(read, covered).contains(&symbol);
}

BlockTemporaries blockTemporaries(std::span<const AssignInfo> writes) {
    using namespace slang::ast;
    std::vector<const ValueSymbol*> written; // with blocking assignments
    std::unordered_map<const ValueSymbol*, std::vector<const AssignInfo*>> stores;
    std::unordered_set<const ValueSymbol*> used;
    std::unordered_set<const ValueSymbol*> kept;   // hold a value from one clock edge to the next
    std::unordered_set<const ValueSymbol*> partly; // unless what is written before a read is all of it
    std::unordered_set<const Statement*> entered;
    std::unordered_map<const ValueSymbol*, std::span<const BlockStep>> around; // every use so far
    auto use = [&](const ValueSymbol* symbol, std::span<const BlockStep> path) {
        auto& shared = around.try_emplace(symbol, path).first->second;
        const auto last = std::mismatch(shared.rbegin(), shared.rend(), path.rbegin(), path.rend()).first;
        shared = shared.last(static_cast<size_t>(last - shared.rbegin()));
    };
    auto check = [&](const BlockRead& read) {
        for (const auto* symbol : variablesIn(read)) {
            used.insert(symbol);
            use(symbol, read.path);
            const auto& earlier = stores[symbol];
            if (std::any_of(earlier.rbegin(), earlier.rend(),
                            [&](const AssignInfo* store) { return reaches(*store, read) == Reach::All; }) ||
                filledBeforeRead(*symbol, earlier, read))
                continue;
            // `{t, u} = {a, t}` reads what t had before.
            const bool early = earlier.empty() || std::ranges::any_of(earlier, [&](const AssignInfo* store) {
                                   return store->statement == read.statement || sharesLoop(*store, read);
                               });
            (early ? kept : partly).insert(symbol);
        }
    };
    for (const auto& write : writes) {
        for (size_t i = 0; i < write.path.size(); ++i)
            if (entered.insert(write.path[i].statement).second)
                check(conditionsOf(write, i));
        check(readBy(write));
        kept.merge(variablesIn({nullptr, {}, write.jumps}));
        const auto* target = writtenVariable(*write.target);
        if (write.used_in_call)
            used.insert(target);
        use(target, write.path);
        if (write.assignment->isNonBlocking() || partly.contains(target))
            kept.insert(target);
        auto& earlier = stores[target];
        if (earlier.empty())
            written.push_back(target);
        earlier.push_back(&write);
    }
    BlockTemporaries result;
    for (const auto* symbol : written) {
        if (!symbol || !(used.contains(symbol) || isBlockLocal(*symbol)))
            continue; // keep the row of a register that nothing reads
        // Each run starts with a new automatic variable, whatever part of it the run writes.
        const auto* variable = symbol->as_if<VariableSymbol>();
        if ((variable && variable->lifetime == VariableLifetime::Automatic) ||
            !(kept.contains(symbol) || partly.contains(symbol))) {
            result.known.push_back(symbol);
        } else if (!kept.contains(symbol)) {
            const auto& shared = around.at(symbol);
            const auto branch = std::ranges::find_if(shared, [](const BlockStep& step) { return step.arm; });
            result.if_filled.emplace(symbol, branch == shared.end() ? nullptr : branch->arm);
        }
    }
    return result;
}

std::optional<slang::ConstantRange> selectedIndices(const slang::ast::Expression& select,
                                                    const slang::ast::Expression& value) {
    using namespace slang::ast;
    if (!value.type || !value.type->hasFixedRange())
        return std::nullopt;
    if (!value.type->isIntegral()) {
        const auto* row = value.type->getArrayElementType();
        if (!row || !row->isFixedSize())
            return std::nullopt;
    }
    const auto range = value.type->getFixedRange();
    auto index = [](const Expression& expr) -> std::optional<int32_t> {
        for (const auto& [fixed, number] : g_fixed_indices)
            if (fixed == &expr)
                return number;
        // slang gives no constant to the literals with which it divides a connection among an array.
        if (const auto* literal = expr.as_if<IntegerLiteral>())
            return literal->getValue().as<int32_t>();
        const auto* value = expr.getConstant();
        if (!value || !value->isInteger())
            return std::nullopt;
        return value->integer().as<int32_t>();
    };
    std::optional<slang::ConstantRange> result;
    if (select.kind == ExpressionKind::ElementSelect) {
        if (const auto bit = index(select.as<ElementSelectExpression>().selector()))
            result = slang::ConstantRange(*bit, *bit);
    } else {
        const auto& part = select.as<RangeSelectExpression>();
        const auto first = index(part.left());
        const auto second = index(part.right());
        if (!first || !second)
            return std::nullopt;
        const auto kind = part.getSelectionKind();
        if (kind == RangeSelectionKind::Simple)
            result = slang::ConstantRange(*first, *second);
        else
            result = slang::ConstantRange::getIndexedRange(*first, *second, range.isLittleEndian(),
                                                           kind == RangeSelectionKind::IndexedUp);
    }
    return result && range.contains(*result) ? result : std::nullopt;
}

const slang::ast::Expression& selectedBase(const slang::ast::Expression& target) {
    return target.kind == slang::ast::ExpressionKind::ElementSelect
               ? target.as<slang::ast::ElementSelectExpression>().value()
               : target.as<slang::ast::RangeSelectExpression>().value();
}

// A generate scope is normally enough to identify a parent signal's
// writer. Two blocks in that same scope can own different slices of it.
static bool sharesParentSignal(const slang::ast::Scope& scope, const std::string& name) {
    using namespace slang::ast;
    const auto blocks = scope.membersOfType<ProceduralBlockSymbol>();
    if (std::ranges::distance(blocks) < 2)
        return false;
    bool found = false;
    for (const auto& block : blocks) {
        if (block.procedureKind != ProceduralBlockKind::Always && block.procedureKind != ProceduralBlockKind::AlwaysFF)
            continue;
        const auto& body = block.getBody();
        if (body.kind != StatementKind::Timed || levelSensitive(body.as<TimedStatement>().timing))
            continue;
        std::vector<AssignInfo> writes;
        collectAssignments(body, writes);
        if (std::ranges::none_of(writes, [&](const auto& write) { return write.lhs_name == name; }))
            continue;
        if (found)
            return true;
        found = true;
    }
    return false;
}

void SliceWriters::record(const slang::ast::Scope& scope, const std::string& name,
                          const slang::ast::Expression& target) {
    using EK = slang::ast::ExpressionKind;
    if (target.kind == EK::ElementSelect || target.kind == EK::RangeSelect) {
        const auto& base = selectedBase(target);
        auto& coverage = ranges_.at(name);
        // Other modules and generate scopes can write the rest of a signal that is named by its path.
        if (coverage.parts.empty() && !namedByPath(target) &&
            !scope.find(std::string_view(name).substr(0, name.find_first_of(".["))) &&
            !sharesParentSignal(scope, name)) {
            ranges_.erase(name);
            return;
        }
        if (auto range = selectedIndices(target, base)) {
            // Complementary slices in different rows do not cover the array.
            coverage.nested |= base.kind == EK::ElementSelect || base.kind == EK::RangeSelect;
            coverage.full = base.type->getFixedRange();
            coverage.parts.push_back(*range);
            return;
        }
    }
    // A whole write or a dynamic index can cover any bit.
    ranges_.erase(name);
}

void SliceWriters::finish() {
    for (auto it = ranges_.begin(); it != ranges_.end();) {
        auto& [range, parts, nested] = it->second;
        std::sort(parts.begin(), parts.end(), [](auto a, auto b) { return a.lower() < b.lower(); });
        int64_t next = range.lower();
        for (const auto& part : parts) {
            if (part.lower() > next)
                break;
            next = std::max(next, int64_t(part.upper()) + 1);
        }
        if (!nested && next > range.upper())
            it = ranges_.erase(it);
        else
            ++it;
    }
}

bool levelSensitive(const slang::ast::TimingControl& timing) {
    using TK = slang::ast::TimingControlKind;
    switch (timing.kind) {
    case TK::ImplicitEvent:
        return true;
    case TK::SignalEvent:
        return timing.as<slang::ast::SignalEventControl>().edge == slang::ast::EdgeKind::None;
    case TK::EventList:
        for (const auto* event : timing.as<slang::ast::EventListControl>().events)
            if (!event || !levelSensitive(*event))
                return false;
        return true;
    default:
        return false;
    }
}

static const slang::ast::Expression* writeAddress(const slang::ast::Expression& target) {
    using EK = slang::ast::ExpressionKind;
    if (target.kind == EK::MemberAccess)
        return writeAddress(target.as<slang::ast::MemberAccessExpression>().value());
    if (target.kind != EK::ElementSelect && target.kind != EK::RangeSelect)
        return nullptr;
    // In mem[addr][i*4 +: 4] the memory port is selected by addr.
    if (const auto* address = writeAddress(selectedBase(target)))
        return address;
    const auto& index = target.kind == EK::ElementSelect ? target.as<slang::ast::ElementSelectExpression>().selector()
                                                         : target.as<slang::ast::RangeSelectExpression>().left();
    return index.getConstant() ? nullptr : &index;
}

std::string DynamicWriters::suffix(const slang::ast::Expression& target) {
    if (!scanned_)
        scan();
    const auto it = suffixes_.find(&target);
    return it == suffixes_.end() ? std::string{} : it->second;
}

void DynamicWriters::scan() {
    using namespace slang::ast;
    scanned_ = true;
    struct Port {
        const ProceduralBlockSymbol* block;
        const Expression* target;
        std::string address;
    };
    std::unordered_map<std::string, std::vector<Port>> ports;
    for (const auto& member : scope_.members()) {
        if (member.kind != SymbolKind::ProceduralBlock)
            continue;
        const auto& block = member.as<ProceduralBlockSymbol>();
        if (block.procedureKind != ProceduralBlockKind::Always && block.procedureKind != ProceduralBlockKind::AlwaysFF)
            continue;
        const auto& body = block.getBody();
        if (body.kind != StatementKind::Timed || levelSensitive(body.as<TimedStatement>().timing))
            continue;
        std::vector<AssignInfo> writes;
        collectAssignments(body, writes);
        const SliceWriters slices(scope_, writes);
        auto nameOf = [&](const AssignInfo& write) {
            return write.lhs_name + slices.fixedSuffix(write.lhs_name, *write.target);
        };
        for (const auto& write : writes)
            if (const auto* index = write.target ? writeAddress(*write.target) : nullptr)
                ports[nameOf(write)].push_back({&block, write.target, extractSignalName(*index)});
        // Another write of the name in this block, such as a reset, belongs to its first port.
        for (const auto& write : writes) {
            if (!write.target || writeAddress(*write.target))
                continue;
            const auto it = ports.find(nameOf(write));
            if (it == ports.end())
                continue;
            const auto port = std::ranges::find(it->second, &block, &Port::block);
            if (port != it->second.end())
                it->second.push_back({&block, write.target, port->address});
        }
    }
    for (const auto& [name, writers] : ports) {
        if (writers.front().block == writers.back().block)
            continue;
        // Prefer the actual address signal. Reused or computed addresses
        // need a distinct block identifier to avoid another name collision.
        std::unordered_map<std::string, const ProceduralBlockSymbol*> owners;
        for (const auto& writer : writers) {
            auto [it, inserted] = owners.emplace(writer.address, writer.block);
            if (!inserted && it->second != writer.block)
                it->second = nullptr;
        }
        const ProceduralBlockSymbol* last = nullptr;
        size_t ordinal = 0;
        for (const auto& writer : writers) {
            if (last != writer.block) {
                last = writer.block;
                ++ordinal;
            }
            suffixes_[writer.target] = !writer.address.empty() && owners.at(writer.address)
                                           ? "[" + writer.address + "]"
                                           : "[*]#" + std::to_string(ordinal);
        }
    }
}

std::string SliceWriters::fixedSuffix(const std::string& name, const slang::ast::Expression& target) const {
    if (!ranges_.contains(name))
        return {};
    using EK = slang::ast::ExpressionKind;
    std::string path;
    for (auto* part = &target; part->kind == EK::ElementSelect || part->kind == EK::RangeSelect;
         part = &selectedBase(*part)) {
        const auto selected = selectedIndices(*part, selectedBase(*part));
        if (!selected)
            break;
        const auto suffix =
            part->kind == EK::ElementSelect ? "[" + std::to_string(selected->left) + "]" : selected->toString();
        path.insert(0, suffix);
    }
    return path;
}

} // namespace sv_cdccheck
