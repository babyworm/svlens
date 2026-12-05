#include "InputDrivers.h"
#include <slang/ast/ASTVisitor.h>
#include <slang/ast/LSPUtilities.h>
#include <slang/ast/EvalContext.h>
#include <algorithm>

namespace connect {

using namespace slang::ast;

void InputDrivers::collect(const InstanceSymbol& top) {
    collectScope(top);
}

void InputDrivers::collect(const RootSymbol& root) {
    collectScope(root);
}

void InputDrivers::collectScope(const Symbol& scope) {
    writes_.clear();
    backdriven_.clear();
    memberWrites_.clear();
    const InstanceBodySymbol* owner = nullptr;
    const ProceduralBlockSymbol* process = nullptr;
    // Net ports can collapse electrically. A writer on the receiving end
    // invalidates directional substitution, including through nested ports.
    struct NetPort {
        const NetSymbol* sender;
        const NetSymbol* receiver;
        const Expression* binding;
        const PortSymbol* formal;
    };
    std::vector<NetPort> netPorts;
    // The root is itself a scope and has no enclosing scope.
    const auto* root = scope.as_if<RootSymbol>();
    EvalContext context(root ? ASTContext(*root, LookupLocation::max)
                             : ASTContext(*scope.getParentScope(), LookupLocation::after(scope)));
    slang::BumpAllocator scratch;
    auto targets = [&](const Expression& target, auto&& visit) {
        LSPUtilities::expandIndirectLSPs(scratch, target, context,
                                         [&](const ValueSymbol& symbol, const Expression& lsp, bool written) {
                                             if (written)
                                                 visit(symbol, lsp);
                                         });
    };
    auto mark = [&](const Expression& target) {
        targets(target, [&](const ValueSymbol& symbol, const Expression& lsp) {
            auto& writes = writes_[&symbol];
            if (writes.sites.empty())
                writes.process = process;
            else if (writes.process != process)
                writes.process = nullptr;
            if (std::find(writes.sites.begin(), writes.sites.end(), &target) == writes.sites.end())
                writes.sites.push_back(&target);
            const auto* body = symbol.getParentScope()->getContainingInstance();
            const auto& type = symbol.getType();
            if (!body || body->getDefinition().definitionKind != DefinitionKind::Interface || !type.isIntegral() ||
                type.getBitWidth() > 4096)
                return;
            auto bounds = LSPUtilities::getBounds(lsp, context, type);
            if (bounds && bounds->second < type.getBitWidth())
                memberWrites_[&symbol].push_back({owner, bounds->first, bounds->second});
            else
                memberWrites_[&symbol].push_back({nullptr, 0, type.getBitWidth() - 1});
        });
    };

    auto blockDrive = [&](const Expression& target) {
        targets(target, [&](const ValueSymbol& symbol, const Expression&) { backdriven_.insert(&symbol); });
    };
    auto visitor = makeVisitor(
        [&](auto& self, const GenerateBlockSymbol& block) {
            if (!block.isUninstantiated)
                self.visitDefault(block);
        },
        [&](auto& self, const ProceduralBlockSymbol& block) {
            const auto* enclosing = process;
            process = &block;
            self.visitDefault(block);
            process = enclosing;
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
                const auto* port = conn->port.as_if<PortSymbol>();
                const auto* actual = conn->getExpression();
                if (!port || !actual)
                    continue;
                const auto* assign = actual->as_if<AssignmentExpression>();
                const auto& target = assign ? assign->left() : *actual;
                if (port->direction != ArgumentDirection::In)
                    mark(target);
                const auto* formal = port->internalSymbol ? port->internalSymbol->as_if<NetSymbol>() : nullptr;
                if (!formal && port->internalSymbol)
                    continue;
                targets(target, [&](const ValueSymbol& symbol, const Expression&) {
                    if (const auto* external = symbol.as_if<NetSymbol>()) {
                        if (!formal || port->direction == ArgumentDirection::InOut)
                            backdriven_.insert(external);
                        else if (port->direction == ArgumentDirection::In)
                            netPorts.push_back({external, formal, nullptr, port});
                        else if (port->direction == ArgumentDirection::Out)
                            netPorts.push_back({formal, external, &target, nullptr});
                    }
                });
            }
            const auto* enclosing = owner;
            owner = &inst.body;
            self.visitDefault(inst);
            owner = enclosing;
        },
        [&](auto& self, const PrimitiveInstanceSymbol& prim) {
            if (prim.primitiveType.primitiveKind == PrimitiveSymbol::BiDiSwitch) {
                for (const auto* expr : prim.getPortConnections())
                    blockDrive(*expr);
            }
            self.visitDefault(prim);
        },
        [&](auto& self, const ClockVarSymbol& clockVar) {
            if (clockVar.direction != ArgumentDirection::In)
                if (const auto* target = clockVar.getInitializer()) {
                    mark(*target);
                    blockDrive(*target);
                }
            self.visitDefault(clockVar);
        },
        [&](auto& self, const ProceduralAssignStatement& stmt) {
            if (const auto* assign = stmt.assignment.as_if<AssignmentExpression>())
                blockDrive(assign->left());
            self.visitDefault(stmt);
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
    scope.visit(visitor);
    std::unordered_map<const ValueSymbol*, std::vector<const ValueSymbol*>> upstream;
    for (const auto& [sender, receiver, binding, formal] : netPorts) {
        upstream[receiver].push_back(sender);
        const auto sites = writes(*receiver);
        const auto kind = receiver->netType.netKind;
        bool extraDrive = receiver->getInitializer() ||
                          (kind != NetType::Wire && kind != NetType::Tri && kind != NetType::UWire) ||
                          std::any_of(sites.begin(), sites.end(), [&](auto* site) { return site != binding; });
        for (auto ref = receiver->getFirstPortBackref(); ref; ref = ref->getNextBackreference())
            extraDrive |= ref->port != formal && ref->port->direction != ArgumentDirection::Out;
        if (extraDrive)
            backdriven_.insert(sender);
    }
    std::vector<const ValueSymbol*> pending(backdriven_.begin(), backdriven_.end());
    while (!pending.empty()) {
        auto* receiver = pending.back();
        pending.pop_back();
        if (auto it = upstream.find(receiver); it != upstream.end()) {
            for (auto* sender : it->second) {
                if (backdriven_.insert(sender).second)
                    pending.push_back(sender);
            }
        }
    }
}

std::span<const Expression* const> InputDrivers::writes(const ValueSymbol& symbol) const {
    if (auto it = writes_.find(&symbol); it != writes_.end())
        return it->second.sites;
    return {};
}

bool InputDrivers::writtenOnlyBy(const ValueSymbol& symbol, const ProceduralBlockSymbol& process) const {
    const auto it = writes_.find(&symbol);
    return it != writes_.end() && it->second.process == &process && !mayBackdrive(symbol);
}

std::vector<bool> InputDrivers::ownedMemberBits(const ValueSymbol& symbol, const InstanceBodySymbol& owner) const {
    auto it = memberWrites_.find(&symbol);
    if (it == memberWrites_.end())
        return {};
    std::vector<bool> owned(symbol.getType().getBitWidth()), other(owned.size());
    for (const auto& write : it->second) {
        auto& mask = write.owner == &owner ? owned : other;
        std::fill(mask.begin() + write.first, mask.begin() + write.last + 1, true);
    }
    for (size_t i = 0; i < owned.size(); ++i)
        owned[i] = owned[i] && !other[i];
    return owned;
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
