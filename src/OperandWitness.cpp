#include "OperandWitness.h"
#include <map>

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/types/NetType.h>

namespace connect {

using namespace slang;
using namespace slang::ast;

// Only references to the entire storage object can stand for its value.
const ValueSymbol* OperandWitness::wholeValue(const Expression& expr) {
    const slang::ast::Symbol* symbol = nullptr;
    if (const auto* named = expr.as_if<NamedValueExpression>())
        symbol = &named->symbol;
    else if (const auto* hier = expr.as_if<HierarchicalValueExpression>())
        symbol = &hier->symbol;
    else if (const auto* access = expr.as_if<MemberAccessExpression>()) {
        if (access->member.kind == SymbolKind::ModportPort)
            symbol = &access->member;
    }
    if (symbol && symbol->kind == SymbolKind::ModportPort)
        symbol = symbol->as<ModportPortSymbol>().internalSymbol;
    return symbol ? symbol->as_if<ValueSymbol>() : nullptr;
}

const ValueSymbol* OperandWitness::storage(const Expr& expr) {
    if (const auto* member = expr.as_if<MemberAccessExpression>(); member && member->member.kind == SymbolKind::Field)
        return storage(member->value());
    if (const auto* select = expr.as_if<ElementSelectExpression>())
        return storage(select->value());
    if (const auto* range = expr.as_if<RangeSelectExpression>())
        return storage(range->value());
    return wholeValue(expr);
}

size_t OperandWitness::storageWidth(const Type& type) {
    if (type.isIntegral())
        return type.getBitWidth();
    if (type.isFixedSize() && type.getCanonicalType().kind == SymbolKind::FixedSizeUnpackedArrayType) {
        if (auto* element = type.getArrayElementType(); storageWidth(*element))
            return type.getBitstreamWidth();
    }
    return 0;
}

bool OperandWitness::supported(const Type& type) {
    return type.isIntegral() && type.getBitWidth() && type.getBitWidth() <= 4096;
}

namespace {

ConstantValue unary(UnaryOperator op, const SVInt& v) {
    switch (op) {
    case UnaryOperator::Plus:
        return v;
    case UnaryOperator::Minus:
        return -v;
    case UnaryOperator::BitwiseNot:
        return ~v;
    case UnaryOperator::LogicalNot:
        return SVInt(!v);
    case UnaryOperator::BitwiseOr:
        return SVInt(v.reductionOr());
    case UnaryOperator::BitwiseNor:
        return SVInt(!v.reductionOr());
    case UnaryOperator::BitwiseAnd:
        return SVInt(v.reductionAnd());
    case UnaryOperator::BitwiseNand:
        return SVInt(!v.reductionAnd());
    case UnaryOperator::BitwiseXor:
        return SVInt(v.reductionXor());
    case UnaryOperator::BitwiseXnor:
        return SVInt(!v.reductionXor());
    default:
        return {};
    }
}

// Walk a packed lvalue in least-significant-first order. Each leaf retains
// its offset into the RHS, even when several leaves refer to the same storage.
void visitLvalue(const Expression& lhs, size_t offset, function_ref<void(const Expression&, size_t)> visit) {
    if (auto* concat = lhs.as_if<ConcatenationExpression>()) {
        auto parts = concat->operands();
        for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
            visitLvalue(**it, offset, visit);
            offset += (*it)->type->getBitstreamWidth();
        }
    } else {
        visit(lhs, offset);
    }
}

} // namespace

void OperandWitness::primaryInputs(const InstanceSymbol& top) {
    for (const auto* p : top.body.getPortList()) {
        const auto* port = p->as_if<PortSymbol>();
        if (port && port->direction == ArgumentDirection::In && port->isAnsiPort && port->internalSymbol) {
            if (const auto* symbol = port->internalSymbol->as_if<ValueSymbol>())
                inputs_.insert(symbol);
        }
    }
}

void OperandWitness::assignment(const AssignmentExpression& assign) {
    visitLvalue(assign.left(), 0, [&](const Expr& part, size_t offset) {
        if (const auto* target = storage(part))
            equations_[target].push_back({&part, &assign.right(), nullptr, nullptr, true, &assign.left(), offset});
    });
}

void OperandWitness::member(const Symbol& symbol, const std::string& path, const InstanceBodySymbol* writer) {
    endpoints_[path] = {&symbol, writer};
}

void OperandWitness::port(const PortSymbol& port, const Expr& actual, const std::string& path) {
    if (!port.internalSymbol || !port.isAnsiPort)
        return;
    const auto* internal = port.internalSymbol->as_if<ValueSymbol>();
    if (!internal || !storageWidth(internal->getType()) || storageWidth(internal->getType()) > 4096)
        return;
    if (port.direction == ArgumentDirection::In)
        equations_[internal].push_back({nullptr, &actual, nullptr});
    else if (port.direction == ArgumentDirection::Out) {
        const auto* assignment = actual.as_if<AssignmentExpression>();
        const auto& lhs = assignment ? assignment->left() : actual;
        if (storageWidth(*lhs.type) != storageWidth(internal->getType()))
            return;
        visitLvalue(lhs, 0, [&](const Expr& part, size_t offset) {
            if (auto* target = storage(part))
                equations_[target].push_back({&part, nullptr, internal, nullptr, true, &lhs, offset});
        });
        outputPins_.insert(internal);
    } else
        return;
    member(*internal, path);
}

// Build a topologically ordered program of typed, whole-value equations.
// Index zero means unsupported (and also breaks feedback during construction).
struct OperandWitness::Cone {
    using NodeId = size_t;
    using Evaluate = std::function<ConstantValue(const std::vector<ConstantValue>&)>;
    struct Node {
        std::vector<NodeId> operands;
        Evaluate evaluate;
        NodeId origin; // through representation-preserving copies only
        bool throughSource;
    };

    const OperandWitness& model;
    const InputDrivers& drivers;
    const Symbol& source;
    EvalContext context{source};
    std::vector<Node> nodes{{}};
    std::vector<ConstantValue> values{{}};
    std::unordered_map<const Symbol*, NodeId> signals;
    std::vector<std::pair<NodeId, const Type*>> inputs;
    std::map<NodeId, bool> clocks;
    unsigned work = 0;

    NodeId append(std::vector<NodeId> operands, Evaluate evaluate, NodeId origin = 0) {
        bool throughSource = false;
        for (auto id : operands) {
            if (!id)
                return 0;
            throughSource |= nodes[id].throughSource;
        }
        auto id = nodes.size();
        nodes.push_back({std::move(operands), std::move(evaluate), origin ? origin : id, throughSource});
        values.emplace_back();
        return id;
    }

    NodeId literal(ConstantValue v) {
        if (!v.isInteger())
            return 0;
        auto id = append({}, {});
        values[id] = std::move(v);
        return id;
    }

    NodeId expression(const Expr& expr) {
        if (!supported(*expr.type) || ++work > 8192)
            return 0;
        if (const auto* value = expr.getConstant(); value && value->isInteger())
            return literal(*value);
        if (auto* ref = wholeValue(expr)) {
            if (ref->kind == SymbolKind::Parameter)
                return literal(ref->as<ParameterSymbol>().getValue());
            if (ref->kind == SymbolKind::EnumValue)
                return literal(ref->as<EnumValueSymbol>().getValue());
            return signal(*ref);
        }
        if (const auto* conv = expr.as_if<ConversionExpression>()) {
            auto arg = expression(conv->operand());
            return append({arg},
                          [this, conv, arg](const auto& v) { return conv->applyTo(context, ConstantValue(v[arg])); });
        }
        if (const auto* lit = expr.as_if<IntegerLiteral>())
            return literal(lit->getValue());
        if (const auto* op = expr.as_if<UnaryExpression>()) {
            if (OpInfo::isLValue(op->op))
                return 0;
            auto arg = expression(op->operand());
            return append({arg}, [op, arg](const auto& v) { return unary(op->op, v[arg].integer()); });
        }
        if (const auto* op = expr.as_if<BinaryExpression>()) {
            auto a = expression(op->left());
            if (!a)
                return 0;
            auto b = expression(op->right());
            return append({a, b}, [op, a, b](const auto& v) { return OpInfo::eval(op->op, v[a], v[b]); });
        }
        if (const auto* cond = expr.as_if<ConditionalExpression>()) {
            if (const auto* side = cond->knownSide())
                return expression(*side);
        }
        if (const auto* concat = expr.as_if<ConcatenationExpression>()) {
            std::vector<NodeId> args;
            for (const auto* part : concat->operands()) {
                if (auto id = expression(*part))
                    args.push_back(id);
                else
                    return 0;
            }
            return append(args, [args](const auto& v) {
                std::vector<SVInt> parts;
                for (auto id : args)
                    parts.push_back(v[id].integer());
                return SVInt::concat(parts);
            });
        }
        // Let slang evaluate selectors, ternaries, replications and pure
        // language functions with the actual typed signal values. Keep every
        // free reference in the graph so reconvergence remains visible.
        std::map<const Symbol*, NodeId> refs;
        bool safe = true;
        auto visitor = makeVisitor(
            [&](auto&, const NamedValueExpression& n) {
                if (n.symbol.kind != SymbolKind::Parameter && n.symbol.kind != SymbolKind::EnumValue)
                    refs[&n.symbol] = signal(n.symbol);
            },
            [&](auto&, const HierarchicalValueExpression&) { safe = false; },
            [&](auto&, const AssignmentExpression&) { safe = false; },
            [&](auto& self, const UnaryExpression& u) {
                if (OpInfo::isLValue(u.op))
                    safe = false;
                else
                    self.visitDefault(u);
            },
            [&](auto& self, const CallExpression& c) {
                if (c.isSystemCall() || c.hasOutputArgs())
                    safe = false;
                else
                    self.visitDefault(c);
            });
        expr.visit(visitor);
        if (!safe)
            return 0;
        std::vector<NodeId> args;
        for (const auto& [_, id] : refs)
            args.push_back(id);
        return append(args, [this, &expr, refs = std::move(refs)](const auto& v) {
            context.pushEmptyFrame();
            for (const auto& [ref, id] : refs)
                context.createLocal(ref, v[id]);
            auto value = expr.eval(context);
            context.popFrame();
            return value;
        });
    }

    NodeId signal(const Symbol& symbol) {
        auto [it, inserted] = signals.try_emplace(&symbol, 0);
        if (!inserted)
            return it->second;
        const auto& type = symbol.getType();
        if (!supported(type) || type.isEnum() || drivers.mayBackdrive(symbol))
            return 0;
        if (auto* net = symbol.as_if<NetSymbol>()) {
            auto kind = net->netType.netKind;
            if ((kind != NetType::Wire && kind != NetType::Tri && kind != NetType::UWire) || net->getDelay() ||
                net->getDriveStrength().first || net->getDriveStrength().second)
                return 0;
        }
        if (symbol.kind == SymbolKind::Variable && symbol.getInitializer())
            return 0;
        auto sites = drivers.writes(symbol);
        const auto equations = model.equations_.find(&symbol);
        if (model.inputs_.contains(&symbol)) {
            if (!sites.empty() || equations != model.equations_.end())
                return 0;
            auto id = literal(SVInt(type.getBitWidth(), 0, type.isSigned()));
            inputs.emplace_back(id, &type);
            return signals[&symbol] = id;
        }
        if (equations == model.equations_.end() || (equations->second.size() > 1 && symbol.kind != SymbolKind::Net))
            return 0;
        for (const auto* site : sites) {
            if (std::none_of(equations->second.begin(), equations->second.end(),
                             [&](const Equation& e) { return e.target == site; }))
                return 0;
        }
        NodeId driver = 0;
        for (const auto& eq : equations->second) {
            if ((eq.target && wholeValue(*eq.target) != &symbol) || eq.copyOffset)
                return 0;
            if (eq.clock) {
                auto clock = expression(*eq.clock);
                if (!clock)
                    return 0;
                auto origin = nodes[clock].origin;
                if (!std::any_of(inputs.begin(), inputs.end(), [&](const auto& input) {
                        return input.first == origin && input.second->getBitWidth() == 1;
                    }))
                    return 0;
                auto [it, added] = clocks.emplace(origin, eq.rising);
                if (!added && it->second != eq.rising)
                    return 0;
            }
            const auto& rhsType = eq.copy ? eq.copy->getType() : *eq.rhs->type;
            auto id = eq.copy ? signal(*eq.copy) : expression(*eq.rhs);
            if (!id || rhsType.getBitWidth() != type.getBitWidth())
                return 0;
            if (rhsType.isSigned() != type.isSigned() || rhsType.isFourState() != type.isFourState()) {
                id = append({id}, [&type, id](const auto& v) {
                    return v[id].convertToInt(type.getBitWidth(), type.isSigned(), type.isFourState());
                });
            }
            // Identical copies of one value resolve to that value for all
            // 0/1/X/Z patterns. Other multiple-driver nets are opaque.
            if (driver && nodes[id].origin != nodes[driver].origin)
                return 0;
            if (!driver || nodes[id].throughSource)
                driver = id;
        }
        auto id = append({driver}, [driver](const auto& v) { return v[driver]; }, nodes[driver].origin);
        nodes[id].throughSource |= &symbol == &source;
        return signals[&symbol] = id;
    }

    bool evaluate() {
        for (size_t i = 1; i < nodes.size(); ++i) {
            if (nodes[i].evaluate) {
                values[i] = nodes[i].evaluate(values);
                if (!values[i].isInteger())
                    return false;
            }
        }
        return true;
    }

    bool witness(NodeId sink) {
        if (!sink || !nodes[sink].throughSource)
            return false;
        const auto src = signals.at(&source);
        // An input that also reaches the sink around the chosen pin cannot
        // establish a cofactor. This includes correlated sibling output pins.
        std::vector<bool> bypass(nodes.size());
        bypass[sink] = true;
        for (NodeId id = sink; id > 0; --id) {
            if (bypass[id] && id != src) {
                for (auto operand : nodes[id].operands)
                    bypass[operand] = true;
            }
        }
        unsigned bits = 0;
        for (auto [_, type] : inputs)
            bits += type->getBitWidth();
        if (!bits)
            return false;

        // Exhaust small binary backgrounds. Wider cones use concrete probes
        // only. A missed probe remains unresolved and creates no connection.
        const unsigned trials = bits <= 6 ? 1u << bits : 4u;
        constexpr uint64_t patterns[] = {0, UINT64_MAX, 0x5555555555555555, 0xaaaaaaaaaaaaaaaa};
        for (unsigned i = 0; i < trials; ++i) {
            unsigned offset = 0;
            for (auto [id, t] : inputs) {
                auto width = t->getBitWidth();
                if (bits <= 6)
                    values[id] = SVInt(width, i >> offset, t->isSigned());
                else {
                    auto v = SVInt(64, patterns[i], false).replicate(SVInt((width + 63) / 64)).resize(width);
                    v.setSigned(t->isSigned());
                    values[id] = std::move(v);
                }
                if (auto clk = clocks.find(id); clk != clocks.end())
                    values[id] = SVInt(1, clk->second, false);
                offset += t->getBitWidth();
            }
            if (!evaluate())
                return false;
            auto before = values[sink].integer();
            for (auto [id, t] : inputs) {
                if (bypass[id] || clocks.contains(id))
                    continue;
                SVInt original = values[id].integer();
                for (bitwidth_t bit = 0; bit < t->getBitWidth(); ++bit) {
                    for (logic_t next : {!original[int32_t(bit)], logic_t::x, logic_t::z}) {
                        if (!t->isFourState() && next.isUnknown())
                            continue;
                        SVInt v = original;
                        v.set(bit, bit, SVInt(next));
                        values[id] = std::move(v);
                        if (evaluate() && !exactlyEqual(before, values[sink].integer()))
                            return true;
                    }
                }
                values[id] = original;
            }
        }
        return false;
    }
};

bool OperandWitness::proves(const std::string& source, const std::string& dest, const InputDrivers& drivers) const {
    auto s = endpoints_.find(source), d = endpoints_.find(dest);
    if (s == endpoints_.end() || d == endpoints_.end())
        return false;
    const auto* src = s->second.symbol;
    std::vector<bool> owned;
    if (s->second.writer) {
        owned = drivers.ownedMemberBits(*src, *s->second.writer);
        if (std::none_of(owned.begin(), owned.end(), [](bool b) { return b; }))
            return false;
    }
    // The word-level evaluator can attribute a change only to a whole source.
    if (std::all_of(owned.begin(), owned.end(), [](bool b) { return b; })) {
        Cone cone{*this, drivers, *src};
        if (cone.witness(cone.signal(*d->second.symbol)))
            return true;
    }
    return localWitness(*src, *d->second.symbol, drivers, owned);
}

} // namespace connect
