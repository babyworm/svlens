#include <set>
#include "OperandWitness.h"
#include "WitnessDecisionDiagram.h"

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/types/NetType.h>

namespace connect {
using namespace slang;
using namespace slang::ast;

namespace {
using Bit = WitnessDecisionDiagram::Bit;
using Word = std::vector<Bit>; // least significant bit first
constexpr Bit opaque = WitnessDecisionDiagram::unknown;
using Store = std::unordered_map<const ValueSymbol*, Word>;

const InstanceBodySymbol* parent(const InstanceBodySymbol* body) {
    if (!body || !body->parentInstance)
        return nullptr;
    const auto* scope = body->parentInstance->getParentScope();
    return scope ? scope->getContainingInstance() : nullptr;
}
const Statement& unwrap(const Statement& s) {
    if (auto* b = s.as_if<BlockStatement>())
        return unwrap(b->body);
    return s;
}
} // namespace

void OperandWitness::procedure(const ProceduralBlockSymbol& block) {
    if (block.procedureKind != ProceduralBlockKind::AlwaysFF && block.procedureKind != ProceduralBlockKind::AlwaysComb)
        return;
    auto v = makeVisitor([&](auto&, const AssignmentExpression& a) {
        proceduralWrites_.insert(&a.left());
        if (auto* s = storage(a.left())) {
            auto [it, added] = blocks_.try_emplace(s, &block);
            if (!added && it->second != &block)
                it->second = nullptr;
        }
    });
    block.getBody().visit(v);
    // A clock edge sampling a straight-line list of nonblocking assignments.
    // Preserve the capture equations (including shared data) for the full
    // four-state evaluator, which also handles arithmetic on wide words.
    if (block.procedureKind != ProceduralBlockKind::AlwaysFF)
        return;
    const auto* timed = unwrap(block.getBody()).as_if<TimedStatement>();
    if (!timed)
        return;
    const auto* edge = timed->timing.as_if<SignalEventControl>();
    if (!edge || edge->iffCondition || (edge->edge != EdgeKind::PosEdge && edge->edge != EdgeKind::NegEdge))
        return;
    std::vector<const AssignmentExpression*> captures;
    auto straightLine = [&](auto& self, const Statement& stmt) -> bool {
        auto& body = unwrap(stmt);
        if (auto* list = body.as_if<StatementList>()) {
            for (auto* child : list->list)
                if (!self(self, *child))
                    return false;
            return true;
        }
        auto* es = body.as_if<ExpressionStatement>();
        auto* a = es ? es->expr.as_if<AssignmentExpression>() : nullptr;
        if (!a || !a->isNonBlocking() || a->isCompound() || a->timingControl || !wholeValue(a->left()))
            return false;
        captures.push_back(a);
        return true;
    };
    if (straightLine(straightLine, timed->stmt)) {
        for (auto* a : captures)
            equations_[wholeValue(a->left())].push_back(
                {&a->left(), &a->right(), nullptr, &edge->expr, edge->edge == EdgeKind::PosEdge});
    }
}

// Cut at the producer pins in the enclosing instance. First find a Boolean
// cofactor in the consumer. Then prove both pin tuples using the producers'
// actual equations, sharing each elaborated input and each capture instant.
struct OperandWitness::LocalProof {
    const OperandWitness& model;
    const InputDrivers& drivers;
    const InstanceBodySymbol& scope;
    const Symbol* memberSource;
    const InstanceBodySymbol* inputScope;
    EvalContext context{scope};
    WitnessDecisionDiagram dd;
    enum Mode { Consumer, Producer, Capture };
    Store memo[3];
    std::unordered_map<const Symbol*, Word> cut;
    std::unordered_map<int, std::pair<const Symbol*, size_t>> cutBits;

    std::unordered_set<const ProceduralBlockSymbol*> evaluated[3];
    std::unordered_map<const Symbol*, Word> boundary[2];
    // A proxy is usable only with its defining value and capture condition.
    // Both are immutable for the lifetime of this decision diagram.
    struct Relation {
        Bit proxy, value, condition;
    };
    std::unordered_map<int, Relation> relations;
    std::map<std::pair<Bit, Bit>, Bit> captures;
    static constexpr unsigned workLimit = 200000;
    std::unordered_map<Bit, Bit> factored;
    unsigned work = 0;

    static Word unknown(const Type& type) { return Word(std::min<size_t>(4096, storageWidth(type)), opaque); }
    static bool representable(const Type& type) { return storageWidth(type) && storageWidth(type) <= 4096; }

    Word variables(const Symbol& s) {
        Word w(storageWidth(s.getType()));
        for (auto& b : w)
            b = dd.variable();
        return w;
    }
    Word pins(const Symbol& s) {
        auto [it, added] = cut.try_emplace(&s);
        if (added) {
            it->second = variables(s);
            for (size_t i = 0; i < it->second.size(); ++i)
                if (it->second[i] >= 2)
                    cutBits[dd.node(it->second[i]).variable] = {&s, i};
        }
        return it->second;
    }
    static Word literal(const ConstantValue& v) {
        if (!v.isInteger() || v.integer().getBitWidth() > 4096)
            return {};
        const SVInt& n = v.integer();
        Word w(n.getBitWidth());
        for (size_t i = 0; i < w.size(); ++i) {
            auto b = n[int32_t(i)];
            w[i] = b.isUnknown() ? opaque : static_cast<bool>(b);
        }
        return w;
    }
    Bit any(const Word& w) {
        if (w.empty())
            return opaque;
        Bit r = 0;
        for (auto b : w)
            r = dd.either(r, b);
        return r;
    }
    Bit equal(const Word& l, const Word& r) {
        if (l.empty() || l.size() != r.size())
            return opaque;
        Bit eq = 1;
        for (size_t i = 0; i < l.size(); ++i)
            eq = dd.both(eq, dd.negate(dd.xorOf(l[i], r[i])));
        return eq;
    }
    Word select(Bit c, Word a, const Word& b) {
        if (a.size() != b.size())
            return {};
        for (size_t i = 0; i < a.size(); ++i)
            a[i] = dd.select(c, a[i], b[i]);
        return a;
    }

    // Offsets are storage offsets, so ascending and nonzero-based packed
    // ranges use the same representation as packed struct fields.
    std::optional<size_t> offset(const Expr& expr) {
        if (auto* m = expr.as_if<MemberAccessExpression>()) {
            if (auto* f = m->member.as_if<FieldSymbol>())
                return f->bitOffset;
        }
        if (auto* e = expr.as_if<ElementSelectExpression>()) {
            if (!e->value().type->hasFixedRange())
                return {};
            auto n = e->selector().eval(context);
            if (!n.isInteger())
                return {};
            auto index = n.integer().as<int32_t>();
            auto range = e->value().type->getFixedRange();
            if (index && (n.integer().isSigned() || *index >= 0) && range.containsPoint(*index))
                return size_t(range.translateIndex(*index)) * storageWidth(*expr.type);
        }
        if (auto* r = expr.as_if<RangeSelectExpression>()) {
            if (!r->value().type->isIntegral())
                return {};
            auto range = r->evalRange(context, r->value().type->getDefaultValue(), true);
            if (range)
                return range->lower();
        }
        return {};
    }

    struct Slice {
        const Symbol* symbol;
        size_t start, width;
    };
    std::optional<Slice> slice(const Expr& expr) {
        const Expr* part = &expr;
        size_t start = 0;
        while (!wholeValue(*part)) {
            auto pos = offset(*part);
            if (!pos)
                return {};
            start += *pos;
            if (auto* e = part->as_if<ElementSelectExpression>())
                part = &e->value();
            else if (auto* r = part->as_if<RangeSelectExpression>())
                part = &r->value();
            else if (auto* f = part->as_if<MemberAccessExpression>())
                part = &f->value();
            else
                return {};
        }
        return Slice{wholeValue(*part), start, storageWidth(*expr.type)};
    }

    Word expression(const Expr& e, Mode m, Store* locals = nullptr) {
        if (!representable(*e.type) || ++work > workLimit)
            return {};
        if (auto* c = e.getConstant(); c && c->isInteger())
            return literal(*c);
        if (auto* s = wholeValue(e)) {
            if (locals) {
                if (auto it = locals->find(s); it != locals->end())
                    return it->second;
            }
            if (s->kind == SymbolKind::Parameter || s->kind == SymbolKind::EnumValue)
                return literal(e.eval(context));
            return signal(*s, m);
        }
        auto eval = [&](const Expr& x) { return expression(x, m, locals); };
        if (auto* conv = e.as_if<ConversionExpression>()) {
            if (!conv->operand().type->isIntegral())
                return {};
            auto a = eval(conv->operand());
            if (a.empty())
                return {};
            a.resize(e.type->getBitWidth(), conv->operand().type->isSigned() ? a.back() : 0);
            return a;
        }
        const Expr* base = nullptr;
        if (auto* a = e.as_if<MemberAccessExpression>())
            base = &a->value();
        if (auto* a = e.as_if<ElementSelectExpression>())
            base = &a->value();
        if (auto* a = e.as_if<RangeSelectExpression>())
            base = &a->value();
        if (base) {
            if (auto* root = storage(*base); root && root->kind == SymbolKind::Parameter)
                return literal(e.eval(context));
            auto start = offset(e);
            if (!start)
                return {};
            auto w = eval(*base);
            size_t n = storageWidth(*e.type);
            if (*start > w.size() || n > w.size() - *start)
                return {};
            return Word(w.begin() + *start, w.begin() + *start + n);
        }
        if (auto* u = e.as_if<UnaryExpression>()) {
            auto a = eval(u->operand());
            if (a.empty())
                return {};
            using U = UnaryOperator;
            switch (u->op) {
            case U::Plus:
                return a;
            case U::BitwiseNot:
                for (auto& b : a)
                    b = dd.negate(b);
                return a;
            case U::LogicalNot:
            case U::BitwiseNor:
                return {dd.negate(any(a))};
            case U::BitwiseOr:
                return {any(a)};
            case U::BitwiseAnd:
            case U::BitwiseNand: {
                Bit r = 1;
                for (auto b : a)
                    r = dd.both(r, b);
                return {u->op == U::BitwiseAnd ? r : dd.negate(r)};
            }
            case U::BitwiseXor:
            case U::BitwiseXnor: {
                Bit r = 0;
                for (auto b : a)
                    r = dd.xorOf(r, b);
                return {u->op == U::BitwiseXor ? r : dd.negate(r)};
            }
            default:
                return {};
            }
        }
        if (auto* op = e.as_if<BinaryExpression>()) {
            auto a = eval(op->left()), b = eval(op->right());
            using B = BinaryOperator;
            if (a.empty())
                a = unknown(*op->left().type);
            if (b.empty())
                b = unknown(*op->right().type);
            switch (op->op) {
            case B::LogicalAnd:
                return {dd.both(any(a), any(b))};
            case B::LogicalOr:
                return {dd.either(any(a), any(b))};
            case B::Equality:
            case B::CaseEquality:
                return {equal(a, b)};
            case B::Inequality:
            case B::CaseInequality:
                return {dd.negate(equal(a, b))};
            case B::LogicalShiftLeft:
            case B::ArithmeticShiftLeft: {
                for (size_t i = 0; i < b.size(); ++i) {
                    if (!b[i])
                        continue;
                    size_t shift = i < 32 ? size_t(1) << i : a.size();
                    Word alt(a.size(), 0);
                    if (shift < a.size())
                        std::copy_n(a.begin(), a.size() - shift, alt.begin() + shift);
                    a = select(b[i], alt, a);
                }
                return a;
            }
            default:
                break;
            }
            if (a.size() != b.size())
                return {};
            if (OpInfo::isRelational(op->op)) {
                bool swap = op->op == B::GreaterThan || op->op == B::LessThanEqual;
                if (swap)
                    std::swap(a, b);
                Bit less = 0;
                for (size_t i = 0; i < a.size(); ++i) {
                    if (i + 1 == a.size() && op->left().type->isSigned() && op->right().type->isSigned()) {
                        a[i] = dd.negate(a[i]);
                        b[i] = dd.negate(b[i]);
                    }
                    less = dd.select(dd.xorOf(a[i], b[i]), b[i], less);
                }
                return {(op->op == B::GreaterThanEqual || op->op == B::LessThanEqual) ? dd.negate(less) : less};
            }
            Bit carry = op->op == B::Subtract;
            for (size_t i = 0; i < a.size(); ++i) {
                switch (op->op) {
                case B::BinaryAnd:
                    a[i] = dd.both(a[i], b[i]);
                    break;
                case B::BinaryOr:
                    a[i] = dd.either(a[i], b[i]);
                    break;
                case B::BinaryXor:
                    a[i] = dd.xorOf(a[i], b[i]);
                    break;
                case B::BinaryXnor:
                    a[i] = dd.negate(dd.xorOf(a[i], b[i]));
                    break;
                case B::Add:
                case B::Subtract: {
                    auto rhs = op->op == B::Subtract ? dd.negate(b[i]) : b[i];
                    auto prop = dd.xorOf(a[i], rhs);
                    auto sum = dd.xorOf(prop, carry);
                    carry = dd.select(prop, carry, a[i]);
                    a[i] = sum;
                    break;
                }
                default:
                    return {};
                }
            }
            return a;
        }
        if (auto* cond = e.as_if<ConditionalExpression>()) {
            if (auto* side = cond->knownSide())
                return eval(*side);
            if (cond->conditions.size() == 1 && !cond->conditions[0].pattern)
                return select(any(eval(*cond->conditions[0].expr)), eval(cond->left()), eval(cond->right()));
        }
        if (auto* inside = e.as_if<InsideExpression>()) {
            auto a = eval(inside->left());
            Bit result = 0;
            for (auto* item : inside->rangeList())
                result = dd.either(result, equal(a, eval(*item)));
            return {result};
        }
        auto concat = [&](auto parts) {
            Word w;
            for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
                auto part = eval(**it);
                if (part.empty())
                    part = unknown(*(*it)->type);
                w.insert(w.end(), part.begin(), part.end());
            }
            return w.size() == e.type->getBitWidth() ? w : Word{};
        };
        if (auto* c = e.as_if<ConcatenationExpression>())
            return concat(c->operands());
        if (auto* p = e.as_if<StructuredAssignmentPatternExpression>())
            return concat(p->elements());
        if (auto* p = e.as_if<SimpleAssignmentPatternExpression>())
            return concat(p->elements());
        if (auto* call = e.as_if<CallExpression>(); call && !call->isSystemCall()) {
            auto* fn = std::get<0>(call->subroutine);
            auto args = fn->getArguments();
            if (args.size() != call->arguments().size() || fn->defaultLifetime != VariableLifetime::Automatic)
                return {};
            Store frame;
            for (size_t i = 0; i < args.size(); ++i) {
                if (args[i]->direction != ArgumentDirection::In)
                    return {};
                frame[args[i]] = eval(*call->arguments()[i]);
            }
            Word result;
            if (execute(fn->getBody(), m, frame, &result))
                return result;
        }
        return literal(e.eval(context));
    }

    bool writeIndexed(const ElementSelectExpression& lhs, const Word& value, Mode m, Store& env) {
        const auto& type = *lhs.value().type;
        if (!type.isIntegral() || !type.hasFixedRange())
            return false;
        auto base = slice(lhs.value());
        if (!base || !representable(base->symbol->getType()))
            return false;

        // A constant selector that failed slice() is invalid (including X/Z).
        // An opaque symbolic selector, on the other hand, has no such proof.
        if (lhs.selector().eval(context).isInteger())
            return true;
        auto index = expression(lhs.selector(), m, &env);
        if (index.empty() || std::find(index.begin(), index.end(), opaque) != index.end())
            return false;

        const auto range = type.getFixedRange();
        const size_t width = storageWidth(*lhs.type);
        const auto count = range.fullWidth();
        if (!width || count * width != base->width)
            return false;
        work += count * index.size();
        if (work > workLimit)
            return false;

        auto& word = env.try_emplace(base->symbol, unknown(base->symbol->getType())).first->second;
        if (base->start > word.size() || base->width > word.size() - base->start)
            return false;
        const bool isSigned = lhs.selector().type->isSigned();
        for (int64_t i = range.lower(); i <= range.upper(); ++i) {
            if (i < 0 && !isSigned)
                continue;
            auto encoded = isSigned ? SVInt(i) : SVInt(uint64_t(i));
            if (encoded.getBitWidth() > index.size())
                continue;
            const auto selected = equal(index, literal(encoded.resize(bitwidth_t(index.size()))));
            const size_t start = base->start + size_t(range.translateIndex(int32_t(i))) * width;
            // Each in-range index updates only its own lane. With no match the
            // previous value remains, including a whole-vector default.
            for (size_t bit = 0; bit < width; ++bit) {
                auto& old = word[start + bit];
                old = dd.select(selected, value.size() == width ? value[bit] : opaque, old);
            }
        }
        return true;
    }

    bool write(const Expr& lhs, const Word& value, Mode m, Store& env, bool capture) {
        auto target = slice(lhs);
        if (!target) {
            const auto* element = lhs.as_if<ElementSelectExpression>();
            return !capture && element && writeIndexed(*element, value, m, env);
        }
        if (!representable(target->symbol->getType()))
            return false;
        auto [s, start, width] = *target;
        auto& word = env.try_emplace(s, unknown(s->getType())).first->second;
        if (start > word.size() || width > word.size() - start)
            return false;
        if (value.size() == width)
            std::copy(value.begin(), value.end(), word.begin() + start);
        else
            std::fill_n(word.begin() + start, width, opaque);
        return true;
    }

    void merge(Bit c, Store& left, const Store& right) {
        for (auto& [s, w] : left) {
            auto it = right.find(s);
            w = select(c, w, it == right.end() ? unknown(s->getType()) : it->second);
        }
        for (const auto& [s, w] : right)
            if (!left.contains(s))
                left.emplace(s, select(c, unknown(s->getType()), w));
    }

    bool execute(const Statement& s, Mode m, Store& env, Word* returned = nullptr, bool capture = false) {
        if (++work > workLimit)
            return false;
        if (auto* b = s.as_if<BlockStatement>())
            return execute(b->body, m, env, returned, capture);
        if (auto* list = s.as_if<StatementList>()) {
            for (auto* sub : list->list) {
                if (!execute(*sub, m, env, returned, capture))
                    return false;
                if (returned && !returned->empty())
                    break;
            }
            return true;
        }
        if (auto* decl = s.as_if<VariableDeclStatement>()) {
            auto* init = decl->symbol.getInitializer();
            env[&decl->symbol] = init ? expression(*init, m, &env) : unknown(decl->symbol.getType());
            return true;
        }
        if (auto* r = s.as_if<ReturnStatement>()) {
            if (!returned || !r->expr)
                return false;
            *returned = expression(*r->expr, m, &env);
            return !returned->empty();
        }
        if (auto* stmt = s.as_if<ExpressionStatement>()) {
            const auto* a = stmt->expr.as_if<AssignmentExpression>();
            if (!a || a->isCompound() || a->isLValueArg() || a->timingControl || a->isNonBlocking() != capture)
                return false;

            return write(a->left(), expression(a->right(), m, capture ? nullptr : &env), m, env, capture);
        }
        if (auto* c = s.as_if<ConditionalStatement>()) {
            if (c->conditions.size() != 1 || c->conditions[0].pattern || returned)
                return false;
            Bit cond = any(expression(*c->conditions[0].expr, m, capture ? nullptr : &env));
            Store other = env;
            if (!execute(c->ifTrue, m, env, nullptr, capture))
                return false;
            if (c->ifFalse && !execute(*c->ifFalse, m, other, nullptr, capture))
                return false;
            merge(cond, env, other);
            return true;
        }
        if (auto* c = s.as_if<CaseStatement>()) {
            if (c->condition != CaseStatementCondition::Normal || capture || returned)
                return false;
            auto sel = expression(c->expr, m, &env);
            Store original = env;
            if (c->defaultCase && !execute(*c->defaultCase, m, env))
                return false;
            for (auto it = c->items.rbegin(); it != c->items.rend(); ++it) {
                Bit matches = 0;
                for (auto* e : it->expressions)
                    matches = dd.either(matches, equal(sel, expression(*e, m, &original)));
                Store branch = original;
                if (!execute(*it->stmt, m, branch))
                    return false;
                merge(matches, branch, env);
                env = std::move(branch);
            }
            return true;
        }
        return false;
    }

    Bit captured(Bit value, Bit condition) {
        if (condition <= 0 || value == opaque)
            return opaque;
        if (condition == 1)
            return value;
        auto [it, added] = captures.try_emplace({value, condition});
        if (added) {
            Bit proxy = it->second = dd.variable();
            if (proxy >= 2)
                relations.emplace(dd.node(proxy).variable, Relation{proxy, value, condition});
        }
        return it->second;
    }

    Bit edgeLevel(const SignalEventControl& edge) {
        auto value = expression(edge.expr, Capture);
        if (value.size() != 1)
            return opaque;
        return edge.edge == EdgeKind::PosEdge ? value[0] : dd.negate(value[0]);
    }

    static bool clockEdge(const SignalEventControl* e) {
        return e && !e->iffCondition && (e->edge == EdgeKind::PosEdge || e->edge == EdgeKind::NegEdge);
    }

    Store capture(const TimedStatement& timed) {
        Store env;
        auto& step = unwrap(timed.stmt);
        if (auto* edge = timed.timing.as_if<SignalEventControl>(); clockEdge(edge)) {
            Bit when = edgeLevel(*edge);
            if (when < 2 || !execute(step, Capture, env, nullptr, true))
                return {};
            for (auto& [_, word] : env)
                for (auto& bit : word)
                    bit = captured(bit, when);
            return env;
        }

        auto* list = timed.timing.as_if<EventListControl>();
        auto* cond = step.as_if<ConditionalStatement>();
        if (!list || list->events.size() != 2 || !cond || cond->conditions.size() != 1 || cond->conditions[0].pattern)
            return {};
        const Expr* guard = cond->conditions[0].expr;
        bool activeLow = false;
        if (auto* u = guard->as_if<UnaryExpression>();
            u && (u->op == UnaryOperator::LogicalNot || u->op == UnaryOperator::BitwiseNot)) {
            activeLow = true;
            guard = &u->operand();
        }
        auto* reset = wholeValue(*guard);
        if (!reset || reset->getType().getBitWidth() != 1)
            return {};
        auto* resetEdge = list->events[0]->as_if<SignalEventControl>();
        auto* clock = list->events[1]->as_if<SignalEventControl>();
        if (!clockEdge(resetEdge) || !clockEdge(clock))
            return {};
        if (wholeValue(clock->expr) == reset)
            std::swap(resetEdge, clock);
        if (wholeValue(resetEdge->expr) != reset || wholeValue(clock->expr) == reset ||
            resetEdge->edge != (activeLow ? EdgeKind::NegEdge : EdgeKind::PosEdge))
            return {};

        // All flops sample the same pre-NBA inputs. A dynamic reset may
        // assert without a clock. A statically asserted reset needs a clock.
        Bit asserted = edgeLevel(*resetEdge);
        if (asserted == opaque)
            return {};
        Bit tick = edgeLevel(*clock);
        if (tick < 2)
            tick = 0;
        Bit onReset = asserted == 1 ? tick : asserted;
        Bit onData = dd.both(dd.negate(asserted), tick);
        Bit onEither = dd.either(onReset, onData);
        Store data;
        if (onReset > 0 && !execute(cond->ifTrue, Capture, env, nullptr, true))
            env.clear();
        if (onData > 0 && cond->ifFalse && !execute(*cond->ifFalse, Capture, data, nullptr, true))
            data.clear();

        for (const auto& [s, word] : data)
            env.try_emplace(s, word.size(), opaque);
        for (auto& [s, word] : env) {
            auto it = data.find(s);
            for (size_t i = 0; i < word.size(); ++i) {
                Bit d = it == data.end() ? opaque : it->second[i];
                if (d == opaque)
                    word[i] = captured(word[i], onReset);
                else if (word[i] == opaque)
                    word[i] = captured(d, onData);
                else
                    word[i] = captured(dd.select(asserted, word[i], d), onEither);
            }
        }
        return env;
    }

    void simulate(const ProceduralBlockSymbol& b, Mode m) {
        if (!evaluated[m].insert(&b).second)
            return;
        Store env;
        auto& body = unwrap(b.getBody());
        if (b.procedureKind == ProceduralBlockKind::AlwaysFF) {
            auto* timed = body.as_if<TimedStatement>();
            if (!timed || m == Capture)
                return;
            env = capture(*timed);
        } else if (!execute(body, m, env))
            return;
        for (auto& [s, w] : env) {
            if (auto it = model.blocks_.find(s); it == model.blocks_.end() || it->second != &b)
                continue;
            auto sites = drivers.writes(*s);
            if (std::all_of(sites.begin(), sites.end(), [&](auto* e) { return model.proceduralWrites_.contains(e); }))
                memo[m][s] = std::move(w);
        }
    }

    // A producer implemented entirely as equations of its own inputs has a
    // local output relation we can substitute. Stop at a state or child port.
    std::unordered_map<const Symbol*, bool> combinationalOutputs;
    bool functionOfInputs(const Symbol& s) {
        if (s.kind == SymbolKind::Parameter || s.kind == SymbolKind::EnumValue)
            return true;
        if (auto p = s.getFirstPortBackref(); p && p->port->direction == ArgumentDirection::In)
            return true;
        auto [it, added] = combinationalOutputs.try_emplace(&s, false);
        if (!added)
            return it->second;
        auto eq = model.equations_.find(&s);
        if (eq == model.equations_.end())
            return false;
        for (const auto& q : eq->second) {
            if (!q.rhs || q.clock)
                return false;
            bool known = true;
            auto visit = makeVisitor([&](auto&, const NamedValueExpression& n) { known &= functionOfInputs(n.symbol); },
                                     [&](auto&, const HierarchicalValueExpression&) { known = false; });
            q.rhs->visit(visit);
            if (!known)
                return false;
        }
        return combinationalOutputs[&s] = true;
    }

    Word interfaceValue(const Symbol& formal, Mode m) {
        // Normalize copies and fixed slices at the enclosing interface. Two
        // aliases of a bus share storage, and a local tie-off or transformation
        // is evaluated. Only a driven external port can supply a local value.
        Slice view{&formal, 0, storageWidth(formal.getType())};
        std::unordered_set<const Symbol*> path;
        while (!model.inputs_.contains(view.symbol)) {
            if (!path.insert(view.symbol).second || drivers.mayBackdrive(*view.symbol))
                return {};
            auto equations = model.equations_.find(view.symbol);
            if (equations == model.equations_.end()) {
                if (!model.blocks_.contains(view.symbol))
                    return {};
                auto word = signal(*view.symbol, m);
                if (view.start + view.width > word.size())
                    return {};
                return Word(word.begin() + view.start, word.begin() + view.start + view.width);
            }
            const Equation* selected = nullptr;
            size_t base = 0;
            for (const auto& q : equations->second) {
                auto dst = q.target ? slice(*q.target)
                                    : std::optional<Slice>(Slice{view.symbol, 0, storageWidth(view.symbol->getType())});
                if (!dst)
                    return {};
                if (dst->start + dst->width <= view.start || view.start + view.width <= dst->start)
                    continue;
                if (selected || dst->start > view.start || view.start + view.width > dst->start + dst->width)
                    return {};
                selected = &q;
                base = dst->start;
            }
            if (!selected)
                return {};
            for (auto* write : drivers.writes(*view.symbol)) {
                if (write == (selected->writeSite ? selected->writeSite : selected->target))
                    continue;
                auto other = slice(*write);
                if (!other || (other->start + other->width > view.start && view.start + view.width > other->start))
                    return {};
            }
            view.start -= base;
            if (selected->copy) {
                view.symbol = selected->copy;
                view.start += selected->copyOffset;
                if (!model.outputPins_.contains(view.symbol))
                    return {};
                // Preserve constant functions of the external driver.
                auto impl = model.equations_.find(view.symbol);
                if (impl != model.equations_.end() && impl->second.size() == 1) {
                    const auto& eq = impl->second.front();
                    if (eq.rhs && !eq.clock && eq.target && wholeValue(*eq.target) == view.symbol) {
                        auto value = literal(eq.rhs->eval(context));
                        if (view.start + view.width <= value.size())
                            return Word(value.begin() + view.start, value.begin() + view.start + view.width);
                    }
                }
                // A port can encode correlated bits even when it is the
                // only external interface in the tuple. Substitute its known
                // combinational writers, including disjoint partial assignments.
                if (storageWidth(view.symbol->getType()) > 1 && functionOfInputs(*view.symbol)) {
                    auto bits = signal(*view.symbol, m);
                    if (view.start + view.width > bits.size())
                        return {};
                    return Word(bits.begin() + view.start, bits.begin() + view.start + view.width);
                }
                if (impl == model.equations_.end() && !model.blocks_.contains(view.symbol) &&
                    drivers.writes(*view.symbol).empty())
                    return {};
                break;
            }
            if (!selected->rhs || selected->clock)
                return {};
            auto next = slice(*selected->rhs);
            if (!next || next->symbol->kind == SymbolKind::Parameter || next->symbol->kind == SymbolKind::EnumValue) {
                auto word = expression(*selected->rhs, m);
                if (view.start + view.width > word.size())
                    return {};
                return Word(word.begin() + view.start, word.begin() + view.start + view.width);
            }
            view.symbol = next->symbol;
            view.start += next->start;
        }
        if (drivers.mayBackdrive(*view.symbol) || !representable(view.symbol->getType()) ||
            (model.inputs_.contains(view.symbol) && !drivers.writes(*view.symbol).empty()))
            return {};
        auto& inputs = boundary[m == Capture];
        auto [it, added] = inputs.try_emplace(view.symbol);
        if (added)
            it->second = variables(*view.symbol);
        const auto& word = it->second;
        if (view.start + view.width > word.size())
            return {};
        return Word(word.begin() + view.start, word.begin() + view.start + view.width);
    }

    // A forwarded sample input denotes the same instant in sibling logic
    // reached while reconstructing the caller. Resolve it through the same
    // formal even when the sibling is visited first.
    const Symbol* forwardedSample(const Symbol& input) const {
        for (auto* p : scope.getPortList()) {
            auto* port = p->as_if<PortSymbol>();
            if (!port || port->direction != ArgumentDirection::In || !port->internalSymbol)
                continue;
            auto* formal = port->internalSymbol->as_if<Symbol>();
            auto binding = model.equations_.find(formal);
            if (binding != model.equations_.end() && binding->second.size() == 1) {
                const auto* rhs = binding->second.front().rhs;
                if (rhs && wholeValue(*rhs) == &input)
                    return formal;
            }
        }
        return nullptr;
    }

    Word inputValue(const Symbol& s, Mode m) {
        if (!drivers.writes(s).empty())
            return unknown(s.getType());
        const Symbol* key = &s;
        if (!model.inputs_.contains(&s)) {
            auto binding = model.equations_.find(&s);
            if (binding == model.equations_.end() || binding->second.size() != 1 || !binding->second.front().rhs)
                return unknown(s.getType());
            const auto& actual = *binding->second.front().rhs;
            key = wholeValue(actual);
            if (!key || actual.getConstant())
                return expression(actual, m);

            // Follow whole wire aliases up to the sampled interface. For
            // split bindings the physical copy offsets, not the names of the
            // individual wires, determine the value of each lane.
            std::unordered_set<const Symbol*> visited;
            for (;;) {
                if (!visited.insert(key).second || drivers.mayBackdrive(*key))
                    return unknown(s.getType());
                auto defs = model.equations_.find(key);
                if (defs == model.equations_.end()) {
                    if (!model.inputs_.contains(key) && !model.blocks_.contains(key))
                        return unknown(s.getType());
                    break;
                }
                for (const auto& q : defs->second) {
                    if ((q.target && !wholeValue(*q.target)) ||
                        (q.copy && (m == Capture || q.copyOffset ||
                                    storageWidth(q.copy->getType()) != storageWidth(key->getType()))))
                        return signal(*key, m);
                }
                if (defs->second.size() != 1 || model.blocks_.contains(key))
                    break;
                const auto& q = defs->second.front();
                if (!q.target || !q.rhs || q.clock)
                    break;
                if (q.rhs->getConstant())
                    return expression(*q.rhs, m);
                const auto* alias = wholeValue(*q.rhs);
                if (!alias)
                    break;
                key = alias;
            }
        }
        auto [it, added] = boundary[m == Capture].try_emplace(key);
        if (added)
            it->second = variables(*key);
        return it->second;
    }

    Word signal(const Symbol& s, Mode m) {
        if (!representable(s.getType()) || drivers.mayBackdrive(s))
            return {};
        if (auto it = memo[m].find(&s); it != memo[m].end())
            return it->second;
        Word result = unknown(s.getType());
        memo[m][&s] = result; // break feedback
        auto* owner = s.getParentScope()->getContainingInstance();
        auto eq = model.equations_.find(&s);
        auto portRef = s.getFirstPortBackref();
        bool input = portRef && portRef->port->direction == ArgumentDirection::In;
        if (s.kind == SymbolKind::Variable && s.getInitializer())
            return result;
        if (auto* net = s.as_if<NetSymbol>()) {
            if ((net->netType.netKind != NetType::Wire && net->netType.netKind != NetType::Tri &&
                 net->netType.netKind != NetType::UWire) ||
                net->getDelay() || net->getDriveStrength().first || net->getDriveStrength().second)
                return result;
        }
        if (m == Capture && input && owner == inputScope && owner != &scope && drivers.writes(s).empty()) {
            if (const auto* formal = forwardedSample(s))
                return memo[m][&s] = signal(*formal, m);
        }
        const bool callerInput = inputScope != &scope;
        if (m == Consumer && (&s == memberSource || model.outputPins_.contains(&s) || (owner == &scope && input))) {
            result = pins(s);
        } else if (callerInput &&
                   (model.inputs_.contains(&s) ||
                    (input && ((m == Capture && owner == &scope) ||
                               (m == Producer && owner == inputScope &&
                                s.getType().getCanonicalType().kind == SymbolKind::PackedStructType))))) {
            result = inputValue(s, m);
        } else if (!callerInput && (model.inputs_.contains(&s) ||
                                    (input && (owner == &scope || (m != Consumer && owner == parent(&scope)))))) {
            result = interfaceValue(s, m);
        } else if (auto it = model.blocks_.find(&s); it != model.blocks_.end()) {
            if (it->second)
                simulate(*it->second, m);
            return memo[m][&s];
        } else if (eq != model.equations_.end()) {
            auto sites = drivers.writes(s);
            if (!std::all_of(sites.begin(), sites.end(), [&](auto* e) {
                    return std::any_of(eq->second.begin(), eq->second.end(),
                                       [&](const auto& q) { return e == (q.writeSite ? q.writeSite : q.target); });
                }))
                return result;
            std::vector<bool> written(result.size());
            for (const auto& q : eq->second) {
                Word rhs = q.copy ? signal(*q.copy, m) : expression(*q.rhs, m);
                // Keep a sibling checker/qualifier as a shared predicate when
                // its output also feeds another producer. Its defining equation
                // is enforced for each tuple below, avoiding a parity-network
                // cross product inside an address or opcode decoder.
                if (m == Producer && q.copy) {
                    // An upstream checker need not be a consumer pin. Factor
                    // large scalar predicates as well, and require the proxy
                    // to equal its equation in both feasible tuples.
                    constexpr size_t inlinePredicateNodes = 64;
                    if (inputScope != &scope && !cut.contains(q.copy) && rhs.size() == 1 &&
                        sizeOf(rhs.front()) > inlinePredicateNodes) {
                        auto [it, added] = factored.try_emplace(rhs.front());
                        if (added) {
                            it->second = dd.variable();
                            if (it->second >= 2)
                                relations.emplace(dd.node(it->second).variable, Relation{it->second, rhs.front(), 1});
                        }
                        rhs.front() = it->second;
                    } else if (auto it = cut.find(q.copy); it != cut.end() && it->second.size() == rhs.size()) {
                        for (size_t i = 0; i < rhs.size(); ++i) {
                            Bit proxy = it->second[i], actual = rhs[i];
                            if (proxy >= 2 && actual >= 2 && (dd.node(actual).low > 1 || dd.node(actual).high > 1)) {
                                relations.emplace(dd.node(proxy).variable, Relation{proxy, actual, 1});
                                rhs[i] = proxy;
                            }
                        }
                    }
                }
                auto target = q.target ? slice(*q.target) : std::optional<Slice>(Slice{&s, 0, result.size()});
                if (!target || target->symbol != &s)
                    return memo[m][&s];
                auto pos = target->start, width = target->width;
                if (pos > result.size() || width > result.size() - pos)
                    return memo[m][&s];
                for (size_t i = 0; i < width; ++i) {
                    Bit next = q.copyOffset + width <= rhs.size() ? rhs[q.copyOffset + i] : opaque;
                    if (written[pos + i] && result[pos + i] != next)
                        return memo[m][&s];
                    written[pos + i] = true;
                    result[pos + i] = next;
                }
            }
        }
        return memo[m][&s] = result;
    }

    struct Pin {
        int var;
        Bit input, actual;
        bool bindProxy = false;
    };
    struct Query {
        Bit output = opaque;
        std::set<int> support;
        std::vector<Pin> pins;
        std::vector<Bit> conditions;
        bool ready = false;
    } query;

    // Retain one sink bit across source candidates. All of its cofactors
    // share the same producer pins and the same transitive definitions.
    void selectOutput(Bit f) {
        if (query.output == f)
            return;
        query = {};
        query.output = f;
        std::unordered_set<Bit> seen;
        std::vector<Bit> stack{f};
        while (!stack.empty()) {
            auto id = stack.back();
            stack.pop_back();
            if (id < 2 || !seen.insert(id).second)
                continue;
            auto n = dd.node(id);
            query.support.insert(n.variable);
            stack.push_back(n.low);
            stack.push_back(n.high);
        }
    }

    // Both valuations fix every other interface bit used by this sink bit.
    // A nonzero producer predicate certifies a simultaneous legal valuation.
    bool witness(const Symbol& source, const Symbol& dest, const std::vector<bool>& owned) {
        work = 0;
        auto output = signal(dest, Consumer);
        auto found = cut.find(&source);
        if (found == cut.end())
            return false;
        const Word sourceBits = found->second;
        for (Bit f : output) {
            if (f < 2)
                continue;
            selectOutput(f);
            for (size_t i = 0; i < sourceBits.size(); ++i) {
                if (!owned.empty() && !owned[i])
                    continue;
                Bit x = sourceBits[i];
                if (x < 2)
                    continue;
                auto v = dd.node(x).variable;
                if (!query.support.contains(v))
                    continue;
                Bit diff = dd.xorOf(dd.restrictBit(f, v, false), dd.restrictBit(f, v, true));
                if (diff <= 0)
                    continue;
                if (!query.ready)
                    prepareQuery();
                if (!query.pins.empty() && feasible(diff, v))
                    return true;
            }
        }
        return false;
    }

    std::unordered_map<Bit, size_t> sizes;
    size_t sizeOf(Bit f) {
        if (auto it = sizes.find(f); it != sizes.end())
            return it->second;
        std::unordered_set<Bit> seen;
        std::vector<Bit> todo{f};
        while (!todo.empty()) {
            auto b = todo.back();
            todo.pop_back();
            if (b < 2 || !seen.insert(b).second)
                continue;
            auto n = dd.node(b);
            todo.push_back(n.low);
            todo.push_back(n.high);
        }
        return sizes[f] = seen.size();
    }
    bool joint(std::vector<Bit> terms) {
        // Apply small predicates first. In particular, fixing address and byte
        // lanes before traversing an integrity checker avoids enumerating all
        // parity-equivalent packets. The final predicate is a DAG reachability
        // query in the fixed background.
        std::sort(terms.begin(), terms.end(),
                  [&](Bit a, Bit b) { return std::pair{sizeOf(a), a} < std::pair{sizeOf(b), b}; });
        terms.erase(std::unique(terms.begin(), terms.end()), terms.end());
        std::unordered_map<int, bool> fixed;
        unsigned effort = 0;
        auto search = [&](auto& self, size_t pos, Bit f) -> bool {
            if (f <= 0 || ++effort > 65536)
                return false;
            if (f == 1)
                return ++pos == terms.size() || self(self, pos, terms[pos]);
            if (pos + 1 == terms.size()) {
                std::unordered_set<Bit> visited;
                std::vector<Bit> todo{f};
                while (!todo.empty()) {
                    Bit id = todo.back();
                    todo.pop_back();
                    if (id == 1)
                        return true;
                    if (id == 0 || !visited.insert(id).second)
                        continue;
                    auto n = dd.node(id);
                    auto it = fixed.find(n.variable);
                    if (it == fixed.end() || it->second)
                        todo.push_back(n.high);
                    if (it == fixed.end() || !it->second)
                        todo.push_back(n.low);
                }
                return false;
            }
            auto n = dd.node(f);
            if (auto it = fixed.find(n.variable); it != fixed.end())
                return self(self, pos, it->second ? n.high : n.low);
            fixed[n.variable] = false;
            bool ok = self(self, pos, n.low);
            if (!ok) {
                fixed[n.variable] = true;
                ok = self(self, pos, n.high);
            }
            fixed.erase(n.variable);
            return ok;
        };
        return terms.empty() || search(search, 0, terms.front());
    }

    void prepareQuery() {
        query.ready = true;
        std::vector<Bit> pending;
        for (int v : query.support) {
            if (auto it = cutBits.find(v); it != cutBits.end()) {
                auto [s, i] = it->second;
                if (!memo[Producer].contains(s))
                    signal(*s, Producer);
                const auto& word = memo[Producer].at(s);
                if (i >= word.size() || word[i] == opaque) {
                    query.pins.clear();
                    return;
                }
                query.pins.push_back({v, cut.at(s)[i], word[i]});
            } else if (auto it = relations.find(v); it != relations.end()) {
                // A capture inside the consumer is also a fixed background bit.
                query.pins.push_back({v, it->second.proxy, it->second.proxy});
            } else {
                query.pins.clear();
                return;
            }
            // A directly sampled pin needs only its value and edge guard.
            // Avoid a second SAT variable/equality for every bit of a register.
            auto& actual = query.pins.back().actual;
            if (actual >= 2) {
                auto it = relations.find(dd.node(actual).variable);
                if (it != relations.end() && actual == it->second.proxy) {
                    actual = it->second.value;
                    if (it->second.condition != 1) {
                        query.conditions.push_back(it->second.condition);
                        pending.push_back(it->second.condition);
                    }
                }
            }
            pending.push_back(actual);
        }

        // Visit shared subexpressions once, following only reachable definitions.
        // A proxy that is itself a tuple pin can be bound by a literal in each
        // valuation. Its defining value is already checked via that pin.
        std::unordered_set<Bit> seen;
        std::unordered_set<int> used;
        // Cached producer cones may refer to other endpoints in the same
        // scope. Check the independence of only this query's external cuts.
        const auto mixedCuts = [&](const auto& ports) {
            return ports.size() > 1 && std::any_of(ports.begin(), ports.end(), [&](const auto& port) {
                       return !model.inputs_.contains(port.first);
                   });
        };
        const bool checkBoundaries = mixedCuts(boundary[0]) || mixedCuts(boundary[1]);
        std::unordered_set<int> variablesUsed;
        while (!pending.empty() && (!relations.empty() || checkBoundaries)) {
            Bit bit = pending.back();
            pending.pop_back();
            if (bit < 2 || !seen.insert(bit).second)
                continue;
            auto n = dd.node(bit);
            pending.push_back(n.low);
            pending.push_back(n.high);
            if (checkBoundaries)
                variablesUsed.insert(n.variable);
            auto it = relations.find(n.variable);
            if (it == relations.end() || !used.insert(n.variable).second)
                continue;
            auto [proxy, value, condition] = it->second;
            if (condition != 1)
                query.conditions.push_back(condition);
            if (!query.support.contains(n.variable))
                query.conditions.push_back(dd.select(proxy, value, dd.negate(value)));
            pending.push_back(value);
            pending.push_back(condition);
        }
        if (checkBoundaries) {
            for (const auto& frame : boundary) {
                size_t count = 0;
                bool external = false;
                for (const auto& [symbol, bits] : frame) {
                    if (std::any_of(bits.begin(), bits.end(), [&](Bit bit) {
                            return bit >= 2 && variablesUsed.contains(dd.node(bit).variable);
                        })) {
                        ++count;
                        external |= !model.inputs_.contains(symbol);
                    }
                }
                if (count > 1 && external) {
                    query.pins.clear();
                    return;
                }
            }
        }
        for (auto& pin : query.pins)
            pin.bindProxy = used.contains(pin.var);
    }

    bool feasible(Bit diff, int varied) {
        for (const auto& pin : query.pins) {
            if (pin.actual == 0 || pin.actual == 1) {
                if (pin.var == varied)
                    return false;
                diff = dd.restrictBit(diff, pin.var, pin.actual == 1);
            }
        }
        // Failure to find a tuple in the bounded search is inconclusive.
        for (unsigned trial = 0; trial < 32 && diff > 0; ++trial) {
            std::unordered_map<int, bool> assignment;
            Bit node = diff;
            // Prefer low unsigned words first. This reaches the first hole
            // of sparse decodes even when an upstream route limits the address.
            for (auto it = query.pins.rbegin(); it != query.pins.rend(); ++it) {
                if (it->var == varied)
                    continue;
                if (it->actual < 2) {
                    assignment[it->var] = it->actual == 1;
                    continue;
                }
                bool preferHigh = trial & 1;
                Bit next = dd.restrictBit(node, it->var, preferHigh);
                bool high = next > 0 ? preferHigh : !preferHigh;
                node = next > 0 ? next : dd.restrictBit(node, it->var, high);
                if (node <= 0)
                    return false;
                assignment[it->var] = high;
            }
            std::vector<Bit> lo = query.conditions, hi = query.conditions;
            Bit cube = 1;
            for (auto [v, input, actual, bindProxy] : query.pins) {
                if (bindProxy) {
                    const bool val = assignment.contains(v) ? assignment[v] : (trial & 1);
                    lo.push_back(v == varied || !val ? dd.negate(input) : input);
                    hi.push_back(v == varied || val ? input : dd.negate(input));
                }
                if (v == varied) {
                    lo.push_back(dd.negate(actual));
                    hi.push_back(actual);
                } else {
                    bool value = assignment.contains(v) ? assignment[v] : (trial & 1);
                    cube = dd.both(cube, value ? input : dd.negate(input));
                    auto term = value ? actual : dd.negate(actual);
                    lo.push_back(term);
                    hi.push_back(term);
                }
                if (lo.back() == 0 || hi.back() == 0)
                    break;
            }
            if (joint(std::move(lo)) && joint(std::move(hi)))
                return true;
            diff = dd.both(diff, dd.negate(cube));
        }
        return false;
    }
};

bool OperandWitness::localWitness(const Symbol& source, const Symbol& dest, const InputDrivers& drivers,
                                  const std::vector<bool>& owned) const {
    auto* s = source.getParentScope()->getContainingInstance();
    auto* d = dest.getParentScope()->getContainingInstance();
    const auto* member = owned.empty() ? nullptr : &source;
    if (!s || !d || (!member && !outputPins_.contains(&source)))
        return false;
    std::unordered_set<const InstanceBodySymbol*> ancestors;
    const bool returning = s == d;
    d = parent(d);
    for (auto* a = parent(s); a; a = parent(a))
        ancestors.insert(a);
    while (d && !ancestors.contains(d))
        d = parent(d);
    if (!d)
        return false;
    // For a return into the producing instance, the common scope wires its
    // outputs straight back to its input. Check the caller that supplies
    // this scope as well: an incoming packet may already have been routed.
    const auto* caller = parent(d);
    const auto* inputScope = returning && caller ? caller : d;
    auto& proof = local_[returning];
    if (!proof || &proof->scope != d || proof->memberSource != member || proof->dd.full() ||
        proof->work > LocalProof::workLimit)
        proof.reset(new LocalProof{*this, drivers, *d, member, inputScope});
    return proof->witness(source, dest, owned);
}

} // namespace connect
