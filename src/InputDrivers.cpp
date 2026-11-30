#include "InputDrivers.h"
#include <slang/ast/ASTVisitor.h>
#include <slang/ast/LSPUtilities.h>
#include <slang/ast/EvalContext.h>

namespace connect {

using namespace slang::ast;

void InputDrivers::collect(const InstanceSymbol& top) {
    writes_.clear();
    EvalContext context(top);
    slang::BumpAllocator scratch;
    auto mark = [&](const Expression& actual) {
        const auto* assignment = actual.as_if<AssignmentExpression>();
        const auto& target = assignment ? assignment->left() : actual;
        LSPUtilities::expandIndirectLSPs(scratch, target, context,
                                         [&](const ValueSymbol& symbol, const Expression&, bool written) {
                                             if (written) {
                                                 auto& sites = writes_[&symbol];
                                                 if (std::find(sites.begin(), sites.end(), &target) == sites.end())
                                                     sites.push_back(&target);
                                             }
                                         });
    };

    auto visitor = makeVisitor(
        [&](auto& self, const GenerateBlockSymbol& block) {
            if (!block.isUninstantiated)
                self.visitDefault(block);
        },
        [&](auto& self, const AssignmentExpression& assign) {
            mark(assign.left());
            self.visitDefault(assign);
        },
        [&](auto& self, const UnaryExpression& expr) {
            if (expr.op == UnaryOperator::Preincrement || expr.op == UnaryOperator::Predecrement ||
                expr.op == UnaryOperator::Postincrement || expr.op == UnaryOperator::Postdecrement)
                mark(expr.operand());
            self.visitDefault(expr);
        },
        [&](auto& self, const InstanceSymbol& inst) {
            for (const auto* conn : inst.getPortConnections()) {
                if (conn->port.kind != SymbolKind::Port ||
                    conn->port.as<PortSymbol>().direction == ArgumentDirection::In)
                    continue;
                if (const auto* actual = conn->getExpression())
                    mark(*actual);
            }
            self.visitDefault(inst);
        },
        [&](auto& self, const CallExpression& call) {
            if (!call.isSystemCall()) {
                const auto formals = std::get<0>(call.subroutine)->getArguments();
                const auto actuals = call.arguments();
                for (size_t i = 0; i < std::min(formals.size(), actuals.size()); ++i)
                    if (formals[i]->direction == ArgumentDirection::Ref)
                        mark(*actuals[i]);
            } else if (call.hasOutputArgs()) {
                // System tasks can write memory or variables directly, without
                // a synthesized assignment expression for the output argument.
                for (const auto* actual : call.arguments())
                    mark(*actual);
            }
            self.visitDefault(call);
        },
        [&](auto&, const NetAliasSymbol& alias) {
            for (const auto* net : alias.getNetReferences())
                mark(*net);
        });
    top.visit(visitor);
}

std::span<const Expression* const> InputDrivers::writes(const ValueSymbol& symbol) const {
    if (auto it = writes_.find(&symbol); it != writes_.end())
        return it->second;
    return {};
}

const ValueSymbol* InputDrivers::floatingSource(const Expression& actual) const {
    const ValueSymbol* floating = nullptr;
    bool hasSource = false;
    auto read = [&](const ValueSymbol& symbol) {
        if (symbol.kind == SymbolKind::Parameter || symbol.kind == SymbolKind::EnumValue)
            return;
        if ((symbol.kind != SymbolKind::Net && symbol.kind != SymbolKind::Variable) || writes_.contains(&symbol) ||
            symbol.getInitializer()) {
            hasSource = true;
            return;
        }
        for (auto ref = symbol.getFirstPortBackref(); ref; ref = ref->getNextBackreference()) {
            if (ref->port->direction != ArgumentDirection::Out) {
                hasSource = true;
                return;
            }
        }
        if (symbol.kind == SymbolKind::Net) {
            const auto kind = symbol.as<NetSymbol>().netType.netKind;
            if (kind == NetType::Tri0 || kind == NetType::Tri1 || kind == NetType::Supply0 ||
                kind == NetType::Supply1 || kind == NetType::UserDefined) {
                hasSource = true;
                return;
            }
        }
        if (!floating)
            floating = &symbol;
    };
    auto visitor = makeVisitor([&](auto&, const NamedValueExpression& ref) { read(ref.symbol); },
                               [&](auto&, const HierarchicalValueExpression& ref) { read(ref.symbol); },
                               [&](auto&, const CallExpression&) { hasSource = true; },
                               [&](auto& self, const ConditionalExpression& cond) {
                                   if (const auto* selected = cond.knownSide())
                                       selected->visit(self);
                                   else
                                       self.visitDefault(cond);
                               });
    actual.visit(visitor);
    return hasSource ? nullptr : floating;
}

} // namespace connect
