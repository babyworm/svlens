#include "continuous_drivers.h"
#include "fifo_pointer_review.h"
#include "sv-cdccheck/ast_utils.h"
#include "sv-cdccheck/sync_verifier.h"

#include "slang/ast/Compilation.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/types/Type.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"

#include <algorithm>
#include <bit>
#include <utility>

namespace sv_cdccheck {
namespace {
using namespace slang::ast;

struct Chain {
    const FFNode* source;
    const FFNode* settled;
};

// These are review hints on an already unsafe path. They must never feed
// isGrayCounter or justify suppressing the storage crossing.
struct Review {
    const InstanceBodySymbol& body;
    ContinuousDrivers drivers;
    EvalContext eval;

    explicit Review(const InstanceBodySymbol& scope) : body(scope), drivers(continuousDrivers(scope)), eval(scope) {}

    const Symbol* local(const FFNode& ff) const {
        const auto* sym = body.find(ff.hier_path.substr(ff.hier_path.rfind('.') + 1));
        return sym && sym->getHierarchicalPath() == ff.hier_path ? sym : nullptr;
    }

    std::optional<uint64_t> number(const Expression& expr) {
        const auto value = expr.eval(eval);
        if (!value.isInteger() || value.integer().hasUnknown())
            return std::nullopt;
        return value.integer().as<uint64_t>();
    }

    const Expression& active(const Expression& expr) {
        const auto& e = expr.unwrapImplicitConversions();
        if (const auto* c = e.as_if<ConditionalExpression>();
            c && c->conditions.size() == 1 && !c->conditions[0].pattern)
            if (const auto v = number(*c->conditions[0].expr))
                return active(*v ? c->left() : c->right());
        return e;
    }

    const Symbol* named(const Expression& expr) {
        const auto* ref = active(expr).as_if<NamedValueExpression>();
        return ref ? &ref->symbol : nullptr;
    }

    // Match the classic power-of-two FIFO tests against the other
    // pointer's final synchronizer stage, including the two wrap bits.
    const Symbol* flag(const Symbol* pointer, const Symbol* remote, uint64_t mask) {
        const Symbol* found = nullptr;
        for (const auto& member : body.members()) {
            const auto* driver = driverOf(member, drivers);
            if (!driver)
                continue;
            const auto* cmp = active(*driver).as_if<BinaryExpression>();
            if (!cmp || cmp->op != BinaryOperator::Equality)
                continue;
            auto matches = [&](const Expression& a, const Expression& b) {
                if (named(a) != pointer)
                    return false;
                if (!mask)
                    return named(b) == remote;
                const auto* op = active(b).as_if<BinaryExpression>();
                return op && op->op == BinaryOperator::BinaryXor &&
                       ((named(op->left()) == remote && number(op->right()) == mask) ||
                        (named(op->right()) == remote && number(op->left()) == mask));
            };
            if (matches(cmp->left(), cmp->right()) || matches(cmp->right(), cmp->left())) {
                if (found)
                    return nullptr;
                found = &member;
            }
        }
        return found;
    }

    bool inhibited(const Expression& expr, const Symbol* signal, unsigned depth = 0) {
        if (depth >= 16)
            return false;
        const auto& e = active(expr);
        if (const auto* ref = named(e)) {
            const auto* driver = driverOf(*ref, drivers);
            return driver && inhibited(*driver, signal, depth + 1);
        }
        if (const auto* neg = e.as_if<UnaryExpression>())
            return (neg->op == UnaryOperator::LogicalNot || neg->op == UnaryOperator::BitwiseNot) &&
                   named(neg->operand()) == signal;
        if (const auto* op = e.as_if<BinaryExpression>()) {
            if (op->op == BinaryOperator::LogicalAnd || op->op == BinaryOperator::BinaryAnd)
                return inhibited(op->left(), signal, depth + 1) || inhibited(op->right(), signal, depth + 1);
            if (op->op == BinaryOperator::LogicalOr)
                return (number(op->left()) == 0 && inhibited(op->right(), signal, depth + 1)) ||
                       (number(op->right()) == 0 && inhibited(op->left(), signal, depth + 1));
        }
        return false;
    }

    bool guarded(const AssignInfo& load, const Symbol* signal) {
        return std::ranges::any_of(load.required, [&](auto* e) { return inhibited(*e, signal); });
    }

    struct Side {
        PointerUpdate update;
        std::vector<AssignInfo> writes;
        size_t index;
        const AssignInfo& load() const { return writes[index]; }
    };

    std::optional<Side> side(const Symbol& pointer) {
        std::optional<Side> result;
        for (const auto& member : body.members()) {
            const auto* block = member.as_if<ProceduralBlockSymbol>();
            if (!block)
                continue;
            const auto* timed = block->getBody().as_if<TimedStatement>();
            if (!timed)
                continue;
            std::vector<AssignInfo> writes;
            collectAssignments(timed->stmt, writes);
            if (!std::ranges::any_of(writes, [&](const auto& w) { return w.target->getSymbolReference() == &pointer; }))
                continue;
            const auto update = reviewPointerUpdate(timed->stmt, pointer);
            if (!update || result)
                return std::nullopt;
            auto pos = std::ranges::find(writes, update->assignment, &AssignInfo::assignment);
            if (pos == writes.end())
                return std::nullopt;
            const auto index = static_cast<size_t>(pos - writes.begin());
            result = Side{*update, std::move(writes), index};
        }
        return result;
    }

    // Several stage bits can be written together. Only identify a valid
    // candidate when one bit has both a default and a read enable.
    const AssignInfo* pipelineDefault(const Side& read, const AssignInfo& fetch) {
        const auto* stage = fetch.target->as_if<ElementSelectExpression>();
        if (!stage || number(stage->selector()) != 0)
            return nullptr;
        const AssignInfo* candidate = nullptr;
        for (const auto& set : read.writes) {
            const auto* bit = set.target->as_if<ElementSelectExpression>();
            if (!bit || !named(bit->value()) || set.in_loop || set.guards != read.load().guards ||
                set.required != read.load().required || number(bit->selector()) != 0 || bit->type->getBitWidth() != 1 ||
                number(*set.value) != 1 || set.guards == fetch.guards)
                continue;
            const AssignInfo* last = nullptr;
            for (const auto& init : read.writes) {
                if (&init == &set)
                    break;
                if (init.in_loop || init.guards != fetch.guards || init.required != fetch.required ||
                    init.target->getSymbolReference() != named(bit->value()))
                    continue;
                const auto* lane = init.target->as_if<ElementSelectExpression>();
                if (!lane || !number(lane->selector()))
                    last = nullptr;
                else if (number(lane->selector()) == 0)
                    last = &init;
            }
            if (last && candidate)
                return nullptr;
            if (last)
                candidate = last;
        }
        return candidate;
    }

    void run(CrossingReport& row, const FFNode& ram, const FFNode& sink, Chain tx, Chain rx) {
        const auto* memory = local(ram);
        const auto* pipe = local(sink);
        const auto* wp = local(*tx.source);
        const auto* rp = local(*rx.source);
        const auto* wsync = local(*tx.settled);
        const auto* rsync = local(*rx.settled);
        if (!memory || !pipe || !wp || !rp || !wsync || !rsync)
            return;
        const auto* empty = flag(rp, wsync, 0);
        const auto* full = flag(wp, rsync, 3ULL * (ram.storage_depth / 2));
        if (!empty || !full)
            return;
        const auto write = side(*wp);
        const auto read = side(*rp);
        if (!write || !read)
            return;

        const auto store = std::ranges::find_if(write->writes, [&](const auto& w) {
            const auto* select = w.target->template as_if<ElementSelectExpression>();
            return select && named(select->value()) == memory &&
                   select->selector().getSymbolReference() == write->update.counter &&
                   w.guards == write->load().guards && w.required == write->load().required;
        });
        if (store == write->writes.end())
            return;
        const AssignInfo* fetch = nullptr;
        for (const auto& w : read->writes) {
            const auto* select = active(*w.value).as_if<ElementSelectExpression>();
            if (w.target->getSymbolReference() == pipe && select && named(select->value()) == memory) {
                if (fetch)
                    return;
                fetch = &w;
            }
        }
        if (!fetch)
            return;
        const auto& index = active(*fetch->value).as<ElementSelectExpression>().selector();
        const bool fixed = number(index).has_value();
        if (!fixed && index.getSymbolReference() != read->update.counter)
            return;

        auto note = [&](std::string code, std::string message) {
            if (row.fifo_review.empty())
                row.recommendation = "Review the dual-clock FIFO data path and verify the transfer protocol.";
            row.fifo_review.push_back(std::move(code));
            row.recommendation += " " + message;
        };
        auto checkPointer = [&](const PointerUpdate& update, const std::string& role) {
            if (update.binary_copy)
                note("binary_" + role + "_pointer",
                     "The " + role + " pointer copies a binary count. Check multi-bit transitions.");
            if (update.step != 1)
                note(role + "_pointer_stride", "The " + role + " pointer advances by " + std::to_string(update.step) +
                                                   ". Check skipped addresses and simultaneous bit changes.");
        };
        checkPointer(write->update, "write");
        checkPointer(read->update, "read");
        if (!guarded(*store, full))
            note("full_guard", "Could not confirm that full blocks the RAM write. Check backpressure at capacity.");
        if (!guarded(read->load(), empty))
            note("empty_guard", "Could not confirm that empty blocks read advance. Check for spurious output.");
        if (fixed)
            note("fixed_read_address", "The RAM read uses a constant address. Check word order.");
        const auto* init = pipelineDefault(*read, *fetch);
        if (!init)
            return;
        if (number(*init->value) == 1)
            note("unconditional_valid",
                 "A pipeline bit is set both before and during read advance. Check valid on an empty FIFO.");
        // A local reset can flush the entire valid pipeline after the
        // speculative read. Check other clears independently.
        const auto* valid = init->target->getSymbolReference();
        for (const auto& w : read->writes) {
            if (named(*w.target) != rp || w.required.size() != 1 || number(*w.value) != 0)
                continue;
            const auto* reset = named(*w.required.front());
            if (!reset || guarded(read->load(), reset))
                continue;
            const bool flush = std::ranges::any_of(read->writes, [&](const AssignInfo& clear) {
                return &clear > init && clear.guards == w.guards && clear.required == w.required &&
                       named(*clear.target) == valid && number(*clear.value) == 0;
            });
            if (!flush) {
                note("clear_guard", "Could not confirm that " + std::string(reset->name) +
                                        " blocks read advance. Check pipeline validity during reset.");
                break;
            }
        }
    }
};
} // namespace

void SyncVerifier::reviewFifoProtocols(slang::ast::Compilation& compilation) {
    std::unordered_map<std::string, std::vector<Chain>> chains;
    for (const auto& c : crossings_) {
        if (c.sync_stages != 2 || c.fifo_structure || c.relationship != "asynchronous")
            continue;
        const auto* edge = findEdge(c.source_signal, c.dest_signal);
        if (!edge || edge->source->width < 3 || edge->source->module_path != edge->dest->module_path)
            continue;
        if (const auto* end = findNextFF(edge->dest, edge))
            chains[edge->source->module_path].push_back({edge->source, end});
    }
    if (chains.empty())
        return;
    for (auto& c : crossings_) {
        if (c.category != ViolationCategory::Violation || c.fifo_structure || c.relationship != "asynchronous" ||
            c.rule != "Ac_cdc01")
            continue;
        const auto* path = findEdge(c.source_signal, c.dest_signal);
        if (!path || path->source->storage_depth < 4 || path->dest->storage_depth < 1)
            continue;
        const auto& ram = *path->source;
        const auto& module = ram.module_path;
        const auto it = chains.find(module);
        if (it == chains.end() || !std::has_single_bit(unsigned(ram.storage_depth)) ||
            path->dest->module_path != module)
            continue;
        const auto width = static_cast<int>(std::bit_width(unsigned(ram.storage_depth)));
        const Chain *tx = nullptr, *rx = nullptr;
        bool ambiguous = false;
        for (const auto& chain : it->second) {
            if (chain.source->width != width || chain.settled->width != width)
                continue;
            if (chain.source->domain == ram.domain && chain.settled->domain == path->dest->domain)
                ambiguous |= std::exchange(tx, &chain) != nullptr;
            if (chain.source->domain == path->dest->domain && chain.settled->domain == ram.domain)
                ambiguous |= std::exchange(rx, &chain) != nullptr;
        }
        if (!tx || !rx || ambiguous)
            continue;
        const auto* scope = compilation.getRoot().lookupName(module);
        if (scope && scope->kind == slang::ast::SymbolKind::Instance)
            Review(scope->as<slang::ast::InstanceSymbol>().body).run(c, ram, *path->dest, *tx, *rx);
    }
}
} // namespace sv_cdccheck
