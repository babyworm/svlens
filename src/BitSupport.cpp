#include "ConnectionExtractor.h"
#include "cdc/bdd.h"
#include "cdc/bit_model.h"
#include "sv-cdccheck/ast_utils.h"

#include <slang/ast/expressions/CallExpression.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/LiteralExpressions.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/expressions/SelectExpressions.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/types/Type.h>

#include <algorithm>
#include <ranges>

namespace connect {
namespace {
using namespace slang::ast;
using namespace sv_cdccheck;

struct Pin {
    const NamedValueExpression* ref;
    std::vector<const Expression*> data, controls;
    void bind(BitModel::Bindings& bindings, const Word& bits) const {
        for (auto* e : data)
            bindings.emplace(e, bits);
        for (auto* e : controls)
            bindings.emplace(e, bits);
    }
};

struct Cone {
    std::vector<Pin> pins;
    bool wiring = false;
    std::unordered_set<const Expression*> reads;
    size_t budget = 16384;

    // The expression evaluator is also used for CDC. Restrict its inputs
    // here to pure packed operations with explicit dependencies.
    bool scan(const Expression& e, bool guard = false, unsigned depth = 0) {
        const auto width = e.type->getBitWidth();
        if (!width || width > 1024 || !e.type->isIntegral() || depth > 48 || budget < width)
            return false;
        budget -= width;
        auto visit = [&](const Expression& v, bool control = false) { return scan(v, guard || control, depth + 1); };
        using EK = ExpressionKind;
        switch (e.kind) {
        case EK::IntegerLiteral:
            return !e.as<IntegerLiteral>().getValue().hasUnknown();
        case EK::UnbasedUnsizedIntegerLiteral:
            return !e.as<UnbasedUnsizedIntegerLiteral>().getValue().hasUnknown();
        case EK::NamedValue: {
            const auto& ref = e.as<NamedValueExpression>();
            const auto& s = ref.symbol;
            if (s.kind == SymbolKind::Parameter || s.kind == SymbolKind::EnumValue)
                return true;
            if ((s.kind != SymbolKind::Net && s.kind != SymbolKind::Variable) ||
                (!e.type->isSimpleBitVector() && e.type->getCanonicalType().kind != SymbolKind::PackedStructType))
                return false;
            if (!reads.insert(&e).second)
                return true;
            auto it = std::ranges::find_if(pins, [&](const Pin& pin) { return &pin.ref->symbol == &s; });
            if (it == pins.end()) {
                if (pins.size() == 64)
                    return false;
                it = pins.emplace(pins.end(), Pin{&ref, {}, {}});
            }
            (guard ? it->controls : it->data).push_back(&e);
            return true;
        }
        case EK::Conversion: {
            const auto& conv = e.as<ConversionExpression>();
            // Both types pass the integral check. BitModel applies the cast's
            // own signedness and width before any outer conversion.
            return (!wiring || conv.isImplicit()) && visit(conv.operand());
        }
        case EK::SimpleAssignmentPattern:
        case EK::StructuredAssignmentPattern:
        case EK::Concatenation:
            for (auto* part : positionalOperands(e))
                if (!visit(*part))
                    return false;
            return true;
        case EK::Replication:
            return visit(e.as<ReplicationExpression>().concat());
        case EK::MemberAccess: {
            // Bind the entire packed input so BitModel applies the field offset.
            const auto& field = e.as<MemberAccessExpression>();
            return field.member.kind == SymbolKind::Field &&
                   field.value().type->getCanonicalType().kind == SymbolKind::PackedStructType && visit(field.value());
        }
        case EK::RangeSelect: {
            const auto& part = e.as<RangeSelectExpression>();
            return visit(part.value()) && visit(part.left(), true) && visit(part.right(), true);
        }
        case EK::ElementSelect: {
            const auto& bit = e.as<ElementSelectExpression>();
            return visit(bit.value()) && visit(bit.selector(), true);
        }
        case EK::Call: {
            const auto& call = e.as<CallExpression>();
            const auto name = call.getSubroutineName();
            return call.isSystemCall() && (name == "$signed" || name == "$unsigned") && call.arguments().size() == 1 &&
                   visit(*call.arguments()[0]);
        }
        case EK::ConditionalOp: {
            const auto& mux = e.as<ConditionalExpression>();
            return !wiring && mux.conditions.size() == 1 && !mux.conditions[0].pattern &&
                   visit(*mux.conditions[0].expr, true) && visit(mux.left()) && visit(mux.right());
        }
        case EK::UnaryOp: {
            const auto& op = e.as<UnaryExpression>();
            return !wiring && !OpInfo::isLValue(op.op) && visit(op.operand(), op.op == UnaryOperator::LogicalNot);
        }
        case EK::BinaryOp: {
            const auto& op = e.as<BinaryExpression>();
            using BO = BinaryOperator;
            const bool shift = op.op == BO::LogicalShiftLeft || op.op == BO::ArithmeticShiftLeft ||
                               op.op == BO::LogicalShiftRight || op.op == BO::ArithmeticShiftRight;
            if (wiring || (shift && op.right().type->getBitWidth() > 64) || (op.op == BO::Multiply && width > 64) ||
                op.op == BO::Power)
                return false;
            return visit(op.left()) && visit(op.right(), shift);
        }
        default:
            return false;
        }
    }
};

Word variables(BitGraph& g, const ValueSymbol& s) {
    Word bits;
    for (uint32_t i = 0; i < s.getType().getBitWidth(); ++i)
        bits.push_back(g.leaf(BitGraph::Kind::Input, {&s, i}));
    return bits;
}

} // namespace

// Only cross an instance boundary for plain lane bindings. A driver in
// the parent remains an independent input, even if it drives a literal.
const Expression* ConnectionExtractor::inputBinding(const ValueSymbol& s) {
    const auto* ref = s.getFirstPortBackref();
    if (!ref || ref->getNextBackreference() || ref->port->direction != ArgumentDirection::In ||
        ref->port->internalSymbol != &s || ref->port->getInternalExpr() || s.getInitializer() ||
        s.isConnectedToRefPort())
        return nullptr;
    const auto* body = s.getParentScope()->getContainingInstance();
    const auto* conn = body && body->parentInstance ? body->parentInstance->getPortConnection(*ref->port) : nullptr;
    return conn ? portExpression(*body->parentInstance, *conn) : nullptr;
}

ConnectionExtractor::Reads ConnectionExtractor::expressionReads(const Expression& expr) {
    Cone cone;
    if (!cone.scan(expr))
        return {};
    return std::move(cone.reads);
}

std::optional<std::vector<ConnectionExtractor::Influence>>
ConnectionExtractor::bitSupport(const Expression& expr, const BlockInputs* block, const Reads* surrounding) {
    using K = BitGraph::Kind;
    if (supportWork_ >= (1u << 24))
        return std::nullopt;
    supportWork_ += 128;
    Cone cone;
    if (block) {
        for (const auto& [read, control] : block->reads)
            if (!cone.scan(*read, control))
                return std::nullopt;
    } else if (!cone.scan(expr)) {
        return std::nullopt;
    }
    if (cone.pins.empty())
        return std::nullopt;
    // Sibling fields may read the same wire. They establish read-only
    // uses without changing their own positional or direct-copy edges.
    if (surrounding)
        cone.reads.insert(surrounding->begin(), surrounding->end());
    // Expand a local wire only when every reference is a read in this
    // expression. A second writer or a port connection disqualifies it.
    std::vector<std::pair<Pin, const Expression*>> drivers;
    for (size_t i = 0; i < cone.pins.size();) {
        const auto& pin = cone.pins[i];
        const auto* driver = privateSource(*pin.ref, &cone.reads);
        if (!driver || (!pin.controls.empty() && !pin.data.empty())) {
            ++i;
            continue;
        }
        if (drivers.size() == 64)
            return std::nullopt;
        drivers.emplace_back(std::move(cone.pins[i]), driver);
        cone.pins.erase(cone.pins.begin() + i);
        if (!cone.scan(*driver, drivers.back().first.data.empty()))
            return std::nullopt;
        i = 0;
    }

    BitGraph g;
    BitModel::Bindings bindings;
    std::unordered_map<const ValueSymbol*, Word> parent;
    // A different node per formal bit preserves its origin. Shared actual
    // lanes get the same decision variable when comparing the two mux arms.
    std::unordered_map<Bit, uint32_t> aliases;
    struct Input {
        const Pin* pin;
        uint32_t bit;
        uint32_t level;
        Bit formal;
        bool control;
    };
    std::vector<Input> inputs;
    std::unordered_map<Bit, size_t> leaf;
    constexpr size_t steps = 131072;
    Effort effort{steps, false};
    try {
        for (const auto& pin : cone.pins) {
            const auto& s = pin.ref->symbol;
            auto bits = variables(g, s);
            Word actual;
            // Any additional reference might drive the input from inside
            // the child or via hierarchy. In that case keep every lane free.
            if (const auto* bound = inputBinding(s); bound && allWireUses(*pin.ref, &cone.reads)) {
                Cone pins;
                pins.wiring = true;
                if (bound->type->getBitWidth() == bits.size() && pins.scan(*bound)) {
                    BitModel::Bindings wiring;
                    for (const auto& p : pins.pins) {
                        const auto* symbol = &p.ref->symbol;
                        auto [it, fresh] = parent.try_emplace(symbol);
                        if (fresh)
                            it->second = variables(g, *symbol);
                        p.bind(wiring, it->second);
                    }
                    actual = BitModel::expression(compilation_, g, *bound, wiring);
                }
            }
            // Keep control reads separate from data reads of the same bus.
            // The BDD still assigns both reads of a lane the same value.
            for (bool control : {false, true}) {
                const auto& refs = control ? pin.controls : pin.data;
                if (refs.empty())
                    continue;
                Word word = control && !pin.data.empty() ? variables(g, s) : bits;
                for (uint32_t i = 0; i < bits.size(); ++i) {
                    const auto value = actual.empty() ? bits[i] : actual[i];
                    if (BitGraph::isConstant(value)) {
                        word[i] = value;
                        continue;
                    }
                    if (inputs.size() >= 1024)
                        return std::nullopt;
                    const uint32_t rank = i * uint32_t(cone.pins.size()) + uint32_t(&pin - cone.pins.data());
                    const auto level = aliases.emplace(value, rank).first->second;
                    leaf.emplace(word[i], inputs.size());
                    inputs.push_back({&pin, i, level, bits[i], control});
                }
                for (auto* ref : refs)
                    bindings.emplace(ref, word);
            }
        }
        Word requiredTrue;
        for (const auto& [pin, e] : std::views::reverse(drivers)) {
            auto value = BitModel::expression(compilation_, g, *e, bindings, nullptr, &requiredTrue);
            if (value.size() != pin.ref->type->getBitWidth())
                return std::nullopt;
            pin.bind(bindings, value);
        }
        std::optional<BitModel::Block> results;
        uint32_t width = expr.type->getBitWidth();
        if (block) {
            // Seed every lane separately. A blocking part-write can read
            // earlier lanes, but any remaining latch leaf fails lowering.
            results.emplace(BitModel::Block{block->body, block->targets});
            width = 0;
            for (const auto* result : block->targets) {
                const auto& target = result->as<NamedValueExpression>().symbol;
                auto& initial = bindings[result];
                for (uint32_t i = 0; i < result->type->getBitWidth(); ++i)
                    initial.push_back(g.leaf(K::Opaque, {&target, i, "a lane without a blocking assignment"}));
                width += result->type->getBitWidth();
            }
        }
        const auto outputs =
            BitModel::expression(compilation_, g, expr, bindings, results ? &*results : nullptr, &requiredTrue);
        supportWork_ += g.size();
        if (outputs.empty() || outputs.size() != width || g.size() > 32768)
            return std::nullopt;

        // Lower only reachable nodes. A reduced decision diagram mentions a
        // variable iff changing it can affect the output for some assignment.
        Bdd bdd(effort, 32768);
        std::vector<Fn> functions(g.size(), None);
        functions[0] = False;
        auto lower = [&](auto&& self, Bit bit, unsigned depth) -> Fn {
            if (depth > 1024)
                throw GiveUp{};
            auto& f = functions[bit >> 1];
            if (f == None) {
                const auto& n = g.node(bit);
                switch (n.kind) {
                case K::Input:
                    f = bdd.variable(inputs[leaf.at(bit & ~Bit(1))].level);
                    break;
                case K::And:
                    f = bdd.both(self(self, n.a, depth + 1), self(self, n.b, depth + 1));
                    break;
                case K::Xor:
                    f = bdd.differ(self(self, n.a, depth + 1), self(self, n.b, depth + 1));
                    break;
                case K::Mux:
                    f = bdd.ite(self(self, n.a, depth + 1), self(self, n.b, depth + 1), self(self, n.c, depth + 1));
                    break;
                default:
                    throw GiveUp{};
                }
            }
            return f ^ (bit & 1);
        };
        // Data and guard reads of a lane have separate nodes but one value.
        // Even a constant output is unreliable if a divisor can be zero.
        for (const auto bit : requiredTrue)
            if (lower(lower, bit, 0) != True)
                return std::nullopt;
        std::vector<Influence> result;
        std::vector<uint32_t> seen(g.size(), 0);
        std::vector<size_t> emitted(g.size(), 0);
        for (uint32_t j = 0; j < outputs.size(); ++j) {
            const auto f = lower(lower, outputs[j], 0);
            // Bound repeated traversals of large output functions as well as construction.
            effort.spend(bdd.size() / 64);
            const auto support = bdd.support(f);
            const auto first = result.size();
            if (support.empty())
                continue;
            // Among aliased pins retain only those actually read by this lane.
            Word todo{outputs[j]};
            while (!todo.empty()) {
                const Bit x = todo.back() & ~Bit(1);
                todo.pop_back();
                if (!x || seen[x >> 1] == j + 1)
                    continue;
                seen[x >> 1] = j + 1;
                effort.spend(1);
                const auto& n = g.node(x);
                if (n.kind == K::Input) {
                    const auto& input = inputs[leaf.at(x)];
                    if (support.contains(input.level)) {
                        // A shift can read a bit both as data and as a
                        // selector. Keep one data edge for that pair.
                        auto& index = emitted[input.formal >> 1];
                        if (index > first) {
                            result[index - 1].control &= input.control;
                            continue;
                        }
                        if (result.size() >= 32768)
                            throw GiveUp{};
                        result.push_back({input.pin->ref, input.bit, j, input.control});
                        index = result.size();
                    }
                } else {
                    todo.push_back(n.a);
                    todo.push_back(n.b);
                    if (n.kind == K::Mux)
                        todo.push_back(n.c);
                }
            }
        }
        supportWork_ += steps - effort.left;
        return result;
    } catch (const GiveUp&) {
    } catch (const BitGraph::TooLarge&) {}
    supportWork_ += steps;
    return std::nullopt;
}

} // namespace connect
