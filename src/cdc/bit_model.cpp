#include "bit_model.h"
#include "../PackedOperands.h"
#include "instance_members.h"
#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/EvalContext.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/util/SmallVector.h"

#include <algorithm>
#include <bit>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace sv_cdccheck {
using namespace slang::ast;
using slang::ConstantValue;

namespace {

constexpr size_t MaxNodes = size_t(4) << 20;
constexpr size_t MaxBlock = size_t(1) << 20; // nodes that one block adds, where a statement it runs counts for four
constexpr uint64_t MaxWidth = 16384;         // bits of one variable
constexpr size_t MaxSteps = 4096;            // iterations of a loop, or places a dynamic index can reach
// Expressions and statements inside one another, where a signal or a function counts for
// twenty. The signals beyond it wait for settle().
constexpr int MaxNesting = 2000;
constexpr Bit None = ~Bit(0);
constexpr Bit Open = None - 1;

// The bits of a value laid out flat, with the left array element on top, or 0
// for a type without a fixed layout. Struct fields sit at FieldSymbol::bitOffset.
uint64_t flatWidth(const Type& type) {
    return type.isBitstreamType(true) && type.isFixedSize() ? type.getBitstreamWidth() : 0;
}

// The select for one bit, counted from the least significant one as above.
std::string selectIn(const Type& type, uint64_t bit) {
    const auto& t = type.getCanonicalType();
    auto element = [&](const Type& of, slang::ConstantRange range) {
        const auto width = flatWidth(of), at = bit / width;
        const auto index = range.isLittleEndian() ? range.lower() + int64_t(at) : range.upper() - int64_t(at);
        return "[" + std::to_string(index) + "]" + selectIn(of, bit % width);
    };
    if (const auto* array = t.as_if<FixedSizeUnpackedArrayType>())
        return element(array->elementType, array->range);
    if (const auto* array = t.as_if<PackedArrayType>())
        return element(array->elementType, array->range);
    if (const auto* list = t.as_if<EnumType>())
        return selectIn(list->baseType, bit);
    const Scope* record = t.as_if<PackedStructType>();
    if (!record)
        record = t.as_if<UnpackedStructType>();
    if (record)
        for (const auto& field : record->membersOfType<FieldSymbol>())
            if (bit >= field.bitOffset && bit - field.bitOffset < flatWidth(field.getType()))
                return "." + std::string(field.name) + selectIn(field.getType(), bit - field.bitOffset);
    return t.isIntegral() && t.getBitWidth() > 1 ? "[" + std::to_string(bit) + "]" : "";
}

bool fits(uint64_t width) {
    return width && width <= MaxWidth;
}

bool isSelect(const Expression& e) {
    return e.kind == ExpressionKind::ElementSelect || e.kind == ExpressionKind::RangeSelect ||
           e.kind == ExpressionKind::MemberAccess;
}

const Expression& baseOf(const Expression& select) {
    if (const auto* element = select.as_if<ElementSelectExpression>())
        return element->value();
    if (const auto* range = select.as_if<RangeSelectExpression>())
        return range->value();
    return select.as<MemberAccessExpression>().value();
}

const SubroutineSymbol* userSubroutine(const CallExpression& call) {
    return call.isSystemCall() ? nullptr : std::get<0>(call.subroutine);
}

// Whether a subroutine declares it: an argument, the result or a variable of its own.
bool isLocal(const ValueSymbol& s) {
    const auto* scope = s.getParentScope();
    while (scope && scope->asSymbol().kind == SymbolKind::StatementBlock)
        scope = scope->asSymbol().getParentScope();
    return scope && scope->asSymbol().kind == SymbolKind::Subroutine;
}

// Whether slang's value of an expression can be wrong. It starts a static variable of a function
// anew for each call, and a pattern with index keys has its elements in reverse.
bool isMisread(const Expression& e) {
    bool found = false;
    std::unordered_set<const Symbol*> seen;
    auto name = [&](auto& self, const ValueExpressionBase& value) {
        const auto* init = value.symbol.kind == SymbolKind::Parameter ? value.symbol.getInitializer() : nullptr;
        if (init && seen.insert(&value.symbol).second)
            init->visit(self);
    };
    auto visitor = makeVisitor(
        [&](auto& self, const CallExpression& call) {
            self.visitDefault(call);
            if (const auto* callee = userSubroutine(call); callee && seen.insert(callee).second)
                callee->getBody().visit(self);
        },
        [&](auto& self, const NamedValueExpression& value) { name(self, value); },
        [&](auto& self, const HierarchicalValueExpression& value) { name(self, value); },
        [&](auto& self, const StructuredAssignmentPatternExpression& pattern) {
            found |= !pattern.indexSetters.empty();
            self.visitDefault(pattern);
        },
        [&](auto&, const VariableDeclStatement& s) { found |= s.symbol.lifetime == VariableLifetime::Static; });
    e.visit(visitor);
    return found;
}

bool isConstant(const ValueSymbol& s) {
    return s.kind == SymbolKind::Parameter || s.kind == SymbolKind::EnumValue;
}

bool isConstant(const Word& w) {
    return !w.empty() && std::ranges::all_of(w, BitGraph::isConstant);
}

// Whether slang rejects a part of some statements, which the model then skips, that assigns something or names what is
// inside a module without a definition. A system task that slang does not know, such as $fsdbDumpvars, does neither.
bool skipsLogic(const Statement& body) {
    struct Rejected : ASTVisitor<Rejected, true, true, true> {
        bool found = false;
        void handle(const InvalidStatement& s) {
            found |= !s.child;
            if (s.child)
                s.child->visit(*this);
        }
        void handle(const InvalidExpression& e) {
            using namespace slang::syntax;
            if (e.child)
                return e.child->visit(*this);
            const auto* call = e.syntax ? e.syntax->as_if<InvocationExpressionSyntax>() : nullptr;
            const SyntaxNode* name = call ? call->left.get() : e.syntax;
            found |= !name || name->kind != SyntaxKind::SystemName;
        }
        void handle(const AssignmentExpression&) { found = true; }
        void handle(const UnaryExpression& e) {
            found |= OpInfo::isLValue(e.op);
            visitDefault(e);
        }
        void handle(const CallExpression& e) {
            found |= userSubroutine(e) != nullptr;
            visitDefault(e);
        }
    };
    // slang marks what contains such a part as well, but not the list of statements in a subroutine.
    if (const auto* list = body.as_if<StatementList>())
        return std::ranges::any_of(list->list, [](const auto* s) { return skipsLogic(*s); });
    Rejected visitor;
    if (body.bad())
        body.visit(visitor);
    return visitor.found;
}

// Calls `f` with every signal an expression or statement names.
template <typename Node, typename F> void eachSignal(const Node& node, F&& f) {
    auto visitor = makeVisitor([&](auto& self, const ValueExpressionBase& e) {
        if (const auto* value = modportValue(e))
            value->visit(self);
        else
            f(canonicalSignal(e.symbol));
    });
    node.visit(visitor);
}

} // namespace

// ── Graph ───────────────────────────────────────────────────────────────────

BitGraph::BitGraph() : table_(size_t(1) << 12) {
    nodes_.push_back({Kind::Constant});
}

Bit BitGraph::append(Node node) {
    if (nodes_.size() >= MaxNodes)
        throw TooLarge();
    nodes_.push_back(node);
    return Bit(nodes_.size() - 1) << 1;
}

Bit BitGraph::leaf(Kind kind, Leaf leaf) {
    leaves_.push_back(std::move(leaf));
    return append({kind, Bit(leaves_.size() - 1)});
}

Bit BitGraph::add(Kind kind, Bit a, Bit b, Bit c) {
    auto slot = [&](const Node& n) {
        uint64_t h = (uint64_t(n.a) << 32 | n.b) * 0x9E3779B97F4A7C15u;
        h = (h ^ (h >> 29) ^ n.c ^ (uint64_t(n.kind) << 40)) * 0xBF58476D1CE4E5B9u;
        return size_t(h ^ (h >> 32)) & (table_.size() - 1);
    };
    if (operators_ * 2 >= table_.size()) {
        table_.assign(table_.size() * 2, 0);
        for (uint32_t n = 1; n < nodes_.size(); ++n) {
            if (isLeaf(nodes_[n]))
                continue;
            auto i = slot(nodes_[n]);
            while (table_[i])
                i = (i + 1) & (table_.size() - 1);
            table_[i] = n;
        }
    }
    const Node node{kind, a, b, c};
    auto i = slot(node);
    for (; table_[i]; i = (i + 1) & (table_.size() - 1)) {
        const auto& n = nodes_[table_[i]];
        if (n.kind == kind && n.a == a && n.b == b && n.c == c)
            return table_[i] << 1;
    }
    const Bit result = append(node);
    table_[i] = result >> 1;
    ++operators_;
    return result;
}

Bit BitGraph::both(Bit a, Bit b) {
    if (a > b)
        std::swap(a, b);
    if (a == False || a == invert(b))
        return False;
    if (a == True || a == b)
        return b;
    return add(Kind::And, a, b, 0);
}

Bit BitGraph::differ(Bit a, Bit b) {
    const Bit flip = (a ^ b) & 1;
    a &= ~Bit(1);
    b &= ~Bit(1);
    if (a > b)
        std::swap(a, b);
    if (a == b)
        return flip;
    if (a == False)
        return b ^ flip;
    return add(Kind::Xor, a, b, 0) ^ flip;
}

Bit BitGraph::choose(Bit condition, Bit yes, Bit no) {
    if (condition & 1) {
        condition ^= 1;
        std::swap(yes, no);
    }
    if (condition == False)
        return no;
    // A repeated selector can arrive separately at nested muxes.
    // Keep the two uses until the receiver can establish a local guard.
    if (yes == no)
        return yes;
    if (yes == invert(no))
        return differ(condition, no);
    if (isConstant(yes))
        return yes == True ? either(condition, no) : both(invert(condition), no);
    if (isConstant(no))
        return no == True ? either(invert(condition), yes) : both(condition, yes);
    const Bit flip = yes & 1;
    return add(Kind::Mux, condition, yes ^ flip, no ^ flip) ^ flip;
}

// ── Model ───────────────────────────────────────────────────────────────────

struct BitModel::Impl {
    using Kind = BitGraph::Kind;
    using Reads = std::shared_ptr<const Word>;
    static constexpr Bit False = BitGraph::False, True = BitGraph::True;

    // Values by symbol, in the order of the first write so that node numbers do
    // not depend on addresses.
    class Vars {
    public:
        const Word* find(const ValueSymbol& s) const {
            const auto it = index_.find(&s);
            return it == index_.end() ? nullptr : &list_[it->second].second;
        }
        void set(const ValueSymbol& s, Word w) {
            const auto [it, added] = index_.try_emplace(&s, list_.size());
            if (added)
                list_.emplace_back(&s, std::move(w));
            else
                list_[it->second].second = std::move(w);
        }
        const std::vector<std::pair<const ValueSymbol*, Word>>& all() const { return list_; }

    private:
        std::vector<std::pair<const ValueSymbol*, Word>> list_;
        std::unordered_map<const ValueSymbol*, size_t> index_;
    };

    // Variables while a block runs. A branch or a function works on a layer over the outer values.
    struct Env {
        const Env* outer = nullptr;
        Vars now, later;  // blocking values, and nonblocking ones that wait for the end of the step
        Bit returned = 0; // when a `return` has ended the function
        const Word* find(Vars Env::* part, const ValueSymbol& s) const {
            for (const auto* env = this; env; env = env->outer)
                if (const auto* w = (env->*part).find(s))
                    return w;
            return nullptr;
        }
    };

    struct Range {
        uint64_t lo, width; // width 0: all bits
        bool vague = false; // an index that varies, such as a loop variable, selects some of them
        bool covers(uint64_t bit) const { return !width || (bit >= lo && bit - lo < width); }
        bool operator==(const Range&) const = default;
    };
    struct Target {
        const ValueSymbol* symbol;
        Range range;
    };
    struct Driver {
        enum Kind : uint8_t {
            Continuous,
            NetValue,
            Output,
            InputParts, // into a port that names parts of signals, such as .ck(clocks[1])
            Combinational,
            Clocked,
            Input,
            Initial,
            Unknown
        } kind;
        const Symbol* owner;              // the assignment, net, port or always block
        const Expression* expr = nullptr; // of a port: its connection
        std::vector<Range> ranges;        // the bits it can write
        bool covers(uint64_t bit, bool exactly = false) const {
            return std::ranges::any_of(ranges, [&](const Range& r) { return r.covers(bit) && !(exactly && r.vague); });
        }
    };
    // Something that writes signals, run once for all of them.
    struct Owner {
        enum { New, Busy, Done } state = New;
        std::vector<const ValueSymbol*> targets;
        std::unordered_set<const ValueSymbol*> known;  // the targets as a set
        std::unordered_set<const ValueSymbol*> hidden; // written inside an expression or a subroutine
        Vars out;
    };
    struct Value {
        enum { New, Busy, Done } state = New;
        Word bits;
    };
    struct Unsupported {
        const char* what;
    };
    // What the expression being evaluated belongs to.
    struct Context {
        const Owner* owner = nullptr;
        bool clocked = false;
        const Statement* body = nullptr;     // of a block that is combinational logic
        const Word* port = nullptr;          // the value behind an output port connection
        const Word* lvalue = nullptr;        // the old value of a compound assignment's target
        const ValueSymbol* result = nullptr; // what a `return` writes
    };

    BitGraph& g;
    EvalContext constants;
    std::unordered_map<const ValueSymbol*, std::vector<Driver>> drivers;
    std::unordered_map<const Symbol*, Owner> owners;
    std::unordered_set<const ValueSymbol*> inputs;
    std::unordered_map<const ValueSymbol*, std::vector<const UninstantiatedDefSymbol*>> attached; // to unknown modules
    std::unordered_set<const ValueSymbol*> elusive; // variables of a subroutine, written inside an expression
    std::unordered_set<const Symbol*> scanned;      // subroutines whose `elusive` variables are known
    std::unordered_set<const ValueSymbol*> late;    // set by an initial block that waits
    // Whether something names what is inside a module without a definition, or such a module reaches signals that its
    // pins do not name. Then a signal that seems to be undriven can have a driver, and any such module can read it.
    // shortcut: one flag for the whole design, look up the signals if it refuses the resets of real designs
    bool unresolved = false;
    std::unordered_map<const Symbol*, const Expression*> overrides; // of a parameter: a defparam, or null for -G
    std::unordered_map<const ValueSymbol*, Word> parameters;
    bool indexed = false; // whether `drivers` is complete
    std::unordered_map<const ValueSymbol*, Value> values;
    std::unordered_map<const ValueSymbol*, Word> holds, states, pendings, starts;
    std::unordered_map<const Statement*, Reads> named; // what a block reads
    std::unordered_map<const Symbol*, Clocking> clockings;
    std::unordered_map<Bit, Bit> nexts;
    std::unordered_map<const Word*, Word> settled_reads;
    std::vector<Bit> settled; // by node; None before and Open while it is worked on
    std::unordered_map<Bit, const Driver*> writers;
    size_t limit = MaxNodes + MaxBlock; // nodes that there can be before the current block is too large
    int nesting = 0;
    struct Nested {
        int& count;
        int by;
        explicit Nested(int& count, int by = 1) : count(count), by(by) { count += by; }
        ~Nested() { count -= by; }
    };
    Context context;

    const Bindings* bindings;
    Word* requiredTrue = nullptr;
    CaseMatches* caseMatches = nullptr;

    Impl(Compilation& compilation, BitGraph& graph, const Bindings* bindings = nullptr)
        : g(graph), constants(ASTContext(compilation.getRoot(), LookupLocation::max)), bindings(bindings) {
        if (bindings)
            return;
        for (const auto* top : compilation.getRoot().topInstances)
            for (const std::string_view text : compilation.getOptions().paramOverrides)
                if (const auto* target = top->body.lookupName(text.substr(0, text.find('='))))
                    overrides.emplace(target, nullptr);
        compilation.getRoot().visit(Defparams{{}, overrides}); // before anything reads a constant
        for (const auto* top : compilation.getRoot().topInstances) {
            for (const auto* symbol : top->body.getPortList()) {
                const auto* port = symbol->as_if<PortSymbol>();
                const auto* inner = port && !port->getInternalExpr() ? port->internalSymbol : nullptr;
                if (inner && ValueSymbol::isKind(inner->kind) && port->direction == ArgumentDirection::In)
                    inputs.insert(&inner->as<ValueSymbol>());
                else
                    enter(*symbol);
            }
            index(top->body);
        }
        indexed = true;
    }

    // Finds what the defparams of a design assign. The last one of a parameter counts.
    // shortcut: slang takes the first one for the generate blocks and widths that it makes, with a warning
    struct Defparams : ASTVisitor<Defparams, false, false> {
        std::unordered_map<const Symbol*, const Expression*>& found;
        void handle(const DefParamSymbol& defparam) {
            const auto& value = defparam.getInitializer();
            const auto [it, added] = found.try_emplace(defparam.getTarget(), &value);
            if (!added && it->second && it->second->sourceRange.start() < value.sourceRange.start())
                it->second = &value;
        }
        void handle(const GenerateBlockSymbol& block) {
            if (!block.isUninstantiated)
                visitDefault(block);
        }
    };

    // ── Who writes what ──

    ConstantValue constantOf(const Expression& e) { return isMisread(e) ? ConstantValue() : folded(e); }

    // The value that slang gives an expression, empty when it is not a constant.
    ConstantValue folded(const Expression& e) {
        if (const auto* known = e.getConstant())
            return *known;
        auto value = e.eval(constants);
        constants.reset();
        return value;
    }

    void record(const Target& target, Driver driver, bool hidden = false) {
        auto& owner = owners[driver.owner];
        const bool first = owner.known.insert(target.symbol).second;
        if (first)
            owner.targets.push_back(target.symbol);
        if (hidden)
            owner.hidden.insert(target.symbol);
        auto& list = drivers[target.symbol];
        auto it = first ? list.end() : std::ranges::find(list, driver.owner, &Driver::owner);
        // `assign {v, v} = w` and a port that is connected like that are two drivers of v.
        if (it == list.end() ||
            (driver.kind < Driver::Combinational &&
             std::ranges::any_of(
                 it->ranges, [&](const Range& r) { return r.covers(target.range.lo) || target.range.covers(r.lo); })))
            it = list.insert(it, std::move(driver));
        if (std::ranges::find(it->ranges, target.range) == it->ranges.end())
            it->ranges.push_back(target.range);
    }

    // The bits of a variable that a select can reach: all of them when an index varies.
    std::optional<Target> locate(const Expression& e) {
        if (const auto* value = modportValue(e))
            return locate(*value);
        if (const auto* s = namedSignal(e))
            return Target{s, {0, flatWidth(s->getType())}};
        if (!isSelect(e))
            return std::nullopt;
        auto target = locate(baseOf(e));
        if (!target || target->range.width != flatWidth(*baseOf(e).type))
            return target;
        const auto at = places(e, nullptr, true);
        if (at && at->list.size() == 1 && at->list[0].lo >= 0) {
            target->range.lo += uint64_t(at->list[0].lo);
            target->range.width = flatWidth(*e.type);
        } else {
            target->range.vague = true;
        }
        return target;
    }

    // Calls `f` with the bits of each variable that an expression or statement names,
    // but not with the constants, such as a genvar that selects a clock.
    template <typename Node, typename F> void eachPart(const Node& node, F&& f) {
        const Expression* inner = nullptr; // the base of a select, which has told its bits
        node.visit(makeVisitor([&]<std::derived_from<Expression> E>(auto& self, const E& e) {
            const auto part = &e == inner ? std::nullopt : locate(e);
            if (part && !isConstant(*part->symbol))
                f(*part);
            inner = isSelect(e) ? &baseOf(e) : nullptr;
            if (const auto* value = part ? nullptr : modportValue(e))
                value->visit(self);
            // `a ^ b ^ ...` nests as deep as it is long.
            std::vector<const Expression*> right;
            const Expression* left = &e;
            for (; left->kind == ExpressionKind::BinaryOp; left = &left->as<BinaryExpression>().left())
                right.push_back(&left->as<BinaryExpression>().right());
            if (right.empty())
                return self.visitDefault(e);
            left->visit(self);
            for (; !right.empty(); right.pop_back())
                right.back()->visit(self);
        }));
    }

    template <typename F> void eachTarget(const Expression& lhs, F&& f) {
        if (const auto parts = positionalOperands(lhs); !parts.empty()) {
            for (const auto* part : parts)
                eachTarget(*part, f);
        } else if (const auto* conversion = lhs.as_if<ConversionExpression>()) {
            eachTarget(conversion->operand(), f);
        } else if (const auto target = locate(lhs)) {
            f(*target);
        } else {
            eachSignal(lhs, [&](const ValueSymbol& s) { f(Target{&s, {}}); });
        }
    }

    // Finds every write of a block, including the ones the evaluator does not run.
    struct Writes : ASTVisitor<Writes, true, true> {
        Impl& m;
        Driver driver;
        bool called = false; // inside a subroutine
        bool waits = false;  // whether it can write after the start
        std::unordered_set<const SubroutineSymbol*> seen;

        Writes(Impl& model, Driver from) : m(model), driver(std::move(from)) {}

        void note(const Expression& lhs, bool hidden) {
            m.eachTarget(lhs, [&](const Target& t) {
                if (isLocal(*t.symbol)) {
                    if (hidden)
                        m.elusive.insert(t.symbol);
                } else if (driver.owner) {
                    m.record(t, driver, hidden || called);
                }
            });
        }
        // An expression that is run for its effect.
        void effect(const Expression& e) {
            if (const auto* body = taskRegisterWrites(e))
                return body->visit(*this);
            if (const auto* assign = e.as_if<AssignmentExpression>()) {
                waits |= assign->timingControl != nullptr;
                note(assign->left(), false);
                assign->left().visit(*this);
                assign->right().visit(*this);
            } else if (const auto* step = e.as_if<UnaryExpression>(); step && OpInfo::isLValue(step->op)) {
                note(step->operand(), false);
                step->operand().visit(*this);
            } else {
                e.visit(*this);
            }
        }
        void handle(const ExpressionStatement& s) { effect(s.expr); }
        template <slang::IsAnyOf<TimedStatement, WaitStatement, WaitOrderStatement> T> void handle(const T& s) {
            waits = true;
            visitDefault(s);
        }
        void handle(const VariableDeclStatement& s) {
            if (const auto* init = s.symbol.getInitializer())
                init->visit(*this);
        }
        void handle(const ForLoopStatement& s) {
            for (const auto* variable : s.loopVars)
                if (const auto* init = variable->getInitializer())
                    init->visit(*this);
            for (const auto* init : s.initializers)
                effect(*init);
            if (s.stopExpr)
                s.stopExpr->visit(*this);
            for (const auto* step : s.steps)
                effect(*step);
            s.body.visit(*this);
        }
        void handle(const AssignmentExpression& e) {
            note(e.left(), true);
            visitDefault(e);
        }
        void handle(const UnaryExpression& e) {
            if (OpInfo::isLValue(e.op))
                note(e.operand(), true);
            visitDefault(e);
        }
        void handle(const CallExpression& e) {
            visitDefault(e); // an output argument is an assignment
            const auto* callee = userSubroutine(e);
            const auto args = e.arguments();
            for (size_t i = 0; callee && i < args.size(); ++i)
                if (callee->getArguments()[i]->direction == ArgumentDirection::Ref)
                    note(*args[i], true);
            // An array method without a result changes the array; the others change their seed.
            const auto name = e.getSubroutineName();
            if (!callee && !args.empty() &&
                (name == "$random" || name == "$urandom" || (e.type->isVoid() && !name.starts_with('$'))))
                note(*args[0], true);
            if (!callee || !seen.insert(callee).second)
                return;
            m.unresolved |= skipsLogic(callee->getBody());
            const bool outer = std::exchange(called, true);
            callee->getBody().visit(*this);
            called = outer;
        }
        // Simulation only.
        void handle(const ImmediateAssertionStatement&) {}
        void handle(const ConcurrentAssertionStatement&) {}
    };

    static Driver::Kind kindOf(const ProceduralBlockSymbol& block) {
        using PK = ProceduralBlockKind;
        if (block.procedureKind == PK::Initial)
            return Driver::Initial;
        if (block.procedureKind == PK::AlwaysComb || block.procedureKind == PK::AlwaysLatch)
            return Driver::Combinational;
        const auto* body = block.getBody().as_if<TimedStatement>();
        if (!body)
            return Driver::Unknown;
        // An event variable and a clocking block have no level.
        auto level = [&](const TimingControl& t) {
            const auto* event = t.as_if<SignalEventControl>();
            return event && event->edge == EdgeKind::None && !event->iffCondition &&
                   block.procedureKind != PK::AlwaysFF && flatWidth(*event->expr.type);
        };
        switch (body->timing.kind) {
        case TimingControlKind::ImplicitEvent:
            return Driver::Combinational;
        case TimingControlKind::SignalEvent:
            return level(body->timing) ? Driver::Combinational : Driver::Clocked;
        case TimingControlKind::EventList: {
            const auto& events = body->timing.as<EventListControl>().events;
            return std::ranges::all_of(events, [&](const auto* e) { return level(*e); }) ? Driver::Combinational
                                                                                         : Driver::Clocked;
        }
        default:
            return Driver::Unknown;
        }
    }

    // Finds the writes of the functions that an expression outside a block calls.
    void sideEffects(const Expression* e, const Symbol& owner) {
        Writes visitor(*this, {Driver::Unknown, &owner});
        if (e)
            e->visit(visitor);
    }

    void unknownWriter(const Expression* e, const Symbol& owner) {
        if (!e)
            return;
        unresolved |= e->bad();
        eachSignal(*e, [&](const ValueSymbol& s) { record({&s, {}}, {Driver::Unknown, &owner, e}); });
    }

    // Whether a module without a definition reaches signals that its pins do not name: by `.*`, through an interface,
    // or inside another such module.
    static bool isOpen(const UninstantiatedDefSymbol& cell) {
        using namespace slang::syntax;
        const auto* syntax = cell.getSyntax() ? cell.getSyntax()->as_if<HierarchicalInstanceSyntax>() : nullptr;
        if (!syntax)
            return true;
        for (const auto* pin : syntax->connections)
            if (pin->kind == SyntaxKind::WildcardPortConnection)
                return true;
        return std::ranges::any_of(cell.getPortConnections(), [](const auto* pin) {
            const auto* simple = pin->template as_if<SimpleAssertionExpr>();
            return simple && (simple->expr.bad() || simple->expr.kind == ExpressionKind::ArbitrarySymbol);
        });
    }

    // The signals that a port carries into its module, beside what the module assigns to them.
    void enter(const Symbol& symbol, const Expression* from = nullptr) {
        if (const auto* parts = symbol.as_if<MultiPortSymbol>())
            for (const auto* part : parts->ports)
                enter(*part, from);
        const auto* port = symbol.as_if<PortSymbol>();
        if (!port || port->direction == ArgumentDirection::Out)
            return;
        if (const auto* names = port->getInternalExpr())
            eachTarget(*names, [&](const Target& t) { record(t, {Driver::Unknown, port, from}); });
        else if (port->internalSymbol && ValueSymbol::isKind(port->internalSymbol->kind))
            record({&port->internalSymbol->as<ValueSymbol>(), {}}, {Driver::Unknown, port, from});
    }

    void indexPorts(const InstanceSymbol& child) {
        for (const auto* conn : child.getPortConnections()) {
            const auto* port = conn->port.as_if<PortSymbol>();
            if (!port) {
                if (conn->port.kind == SymbolKind::MultiPort) {
                    unknownWriter(conn->getExpression(), conn->port);
                    enter(conn->port, conn->getExpression());
                }
                continue;
            }
            const auto* expr = connectionOf(child, *conn);
            const auto* inner = port->internalSymbol && ValueSymbol::isKind(port->internalSymbol->kind)
                                    ? &port->internalSymbol->as<ValueSymbol>()
                                    : nullptr;
            const auto* parts = port->getInternalExpr();
            const auto* output = expr ? expr->as_if<AssignmentExpression>() : nullptr;
            if (port->direction == ArgumentDirection::In && inner && !parts) {
                if (expr)
                    record({inner, {}}, {Driver::Input, port, expr});
                sideEffects(expr, *port);
            } else if (port->direction == ArgumentDirection::In && parts && expr) {
                eachTarget(*parts, [&](const Target& t) { record(t, {Driver::InputParts, port, expr}); });
                sideEffects(expr, *port);
            } else if (port->direction == ArgumentDirection::Out && (inner || parts) && output) {
                eachTarget(output->left(), [&](const Target& t) { record(t, {Driver::Output, port, expr}); });
            } else {
                unknownWriter(expr, *port);
                enter(*port, expr);
            }
        }
    }

    void index(const Scope& scope) {
        for (const auto& member : instanceMembers(scope)) {
            switch (member.kind) {
            case SymbolKind::ContinuousAssign: {
                const auto& assignment = member.as<ContinuousAssignSymbol>().getAssignment();
                unresolved |= assignment.bad();
                Writes(*this, {Driver::Continuous, &member}).effect(assignment);
                break;
            }
            case SymbolKind::Net:
                if (member.as<NetSymbol>().getInitializer())
                    record({&member.as<NetSymbol>(), {}}, {Driver::NetValue, &member});
                sideEffects(member.as<NetSymbol>().getInitializer(), member);
                break;
            case SymbolKind::Variable:
                sideEffects(member.as<VariableSymbol>().getInitializer(), member);
                break;
            case SymbolKind::ProceduralBlock: {
                const auto& block = member.as<ProceduralBlockSymbol>();
                if (block.procedureKind == ProceduralBlockKind::Final) // runs when the simulation ends
                    break;
                unresolved |= skipsLogic(block.getBody());
                Writes visitor(*this, {kindOf(block), &member});
                block.getBody().visit(visitor);
                if (const auto& all = owners[&member].targets; visitor.waits && visitor.driver.kind == Driver::Initial)
                    late.insert(all.begin(), all.end());
                break;
            }
            case SymbolKind::PrimitiveInstance: {
                const auto& gate = member.as<PrimitiveInstanceSymbol>();
                for (const auto* pin : primitiveOutputs(gate))
                    unknownWriter(pin, member);
                break;
            }
            case SymbolKind::NetAlias:
                for (const auto* pin : member.as<NetAliasSymbol>().getNetReferences())
                    unknownWriter(pin, member);
                break;
            case SymbolKind::Instance:
                indexPorts(member.as<InstanceSymbol>());
                index(member.as<InstanceSymbol>().body);
                break;
            case SymbolKind::UninstantiatedDef: {
                const auto& cell = member.as<UninstantiatedDefSymbol>();
                unresolved |= isOpen(cell);
                for (const auto* pin : cell.getPortConnections())
                    eachSignal(*pin, [&](const ValueSymbol& s) { attached[&s].push_back(&cell); });
                break;
            }
            case SymbolKind::GenerateBlock:
                if (!member.as<GenerateBlockSymbol>().isUninstantiated)
                    index(member.as<GenerateBlockSymbol>());
                break;
            case SymbolKind::GenerateBlockArray:
                for (const auto* entry : member.as<GenerateBlockArraySymbol>().entries)
                    if (entry && !entry->isUninstantiated)
                        index(*entry);
                break;
            default:
                break;
            }
        }
    }

    // ── Leaves ──

    Bit unknownBit(const char* what, const ValueSymbol* symbol = nullptr, size_t bit = 0, Reads reads = nullptr) {
        return g.leaf(Kind::Opaque, {symbol, uint32_t(bit), what, std::move(reads)});
    }

    Word unknown(size_t width, const char* what, const ValueSymbol* symbol = nullptr, const Reads& reads = nullptr) {
        Word out;
        out.reserve(width);
        for (size_t i = 0; i < width; ++i)
            out.push_back(unknownBit(what, symbol, i, reads));
        return out;
    }

    const Word& leaves(std::unordered_map<const ValueSymbol*, Word>& cache, Kind kind, const ValueSymbol& s) {
        auto& word = cache[&s];
        if (word.empty())
            for (uint32_t i = 0; i < flatWidth(s.getType()); ++i)
                word.push_back(g.leaf(kind, {&s, i}));
        return word;
    }

    // What a signal holds in a block that has not written it. For combinational
    // logic that is a latch, unless every path writes it.
    Word idle(const ValueSymbol& s) {
        if (!fits(flatWidth(s.getType())))
            return {};
        if (context.clocked)
            return value(s);
        auto& word = holds[&s];
        if (word.empty())
            word = unknown(flatWidth(s.getType()), "a latch", &s);
        return word;
    }

    // What a block of combinational logic reads in a target that it has not written. A bit that only others
    // write has their value.
    Word before(const ValueSymbol& s, const Symbol* owner) {
        auto out = idle(s);
        const auto& all = drivers.at(&s);
        const auto& own = *std::ranges::find(all, owner, &Driver::owner);
        for (size_t i = 0; i < out.size(); ++i)
            if (!own.covers(i, true) && (!own.covers(i) || std::ranges::any_of(all, [&](const Driver& d) {
                    return d.owner != owner && d.kind != Driver::Initial && d.covers(i);
                })))
                out[i] = leaves(pendings, Kind::Pending, s)[i];
        return out;
    }

    // ── Signals ──

    const Word& value(const ValueSymbol& symbol) {
        static const Word unsupported;
        const auto& s = canonicalSignal(symbol);
        if (!fits(flatWidth(s.getType())))
            return unsupported;
        auto& entry = values[&s];
        if (indexed && entry.state == Value::New && nesting < MaxNesting) {
            const Nested level(nesting, 20);
            entry.state = Value::Busy;
            entry.bits = resolve(s);
            entry.state = entry.bits.empty() ? Value::New : Value::Done;
        }
        // The signal, or another output of its driver, is still being computed.
        return entry.state == Value::Done ? entry.bits : leaves(pendings, Kind::Pending, s);
    }

    // The bits of a signal, or nothing while one of its drivers is running.
    Word resolve(const ValueSymbol& s) {
        const auto width = flatWidth(s.getType());
        Word out(width, None);
        const std::vector<Driver> none;
        const auto found = drivers.find(&s);
        const auto& all = found == drivers.end() ? none : found->second;
        auto isVague = [](const Driver& d) {
            return d.kind == Driver::Clocked && std::ranges::any_of(d.ranges, &Range::vague);
        };
        // Several clocked blocks can write a signal, some of them in loops. A run tells which bits.
        const bool parts =
            std::ranges::count(all, Driver::Clocked, &Driver::kind) > 1 && std::ranges::any_of(all, isVague);
        if (std::ranges::any_of(all, [&](const Driver& d) {
                return d.kind < Driver::Clocked + int(parts) && owners.at(d.owner).state == Owner::Busy;
            }))
            return {};
        // A loop index hides which bits a clocked block writes. An assign can have the others,
        // such as the first stage of a shift register.
        enum : uint8_t { Loop, Block, Assign };
        const bool pin = inputs.contains(&s);
        std::vector<uint8_t> by(width, pin ? Assign : Loop);
        std::vector<bool> stored(width, !pin);
        for (uint32_t i = 0; pin && i < width; ++i)
            out[i] = g.leaf(Kind::Input, {&s, i});
        for (const auto& d : all) {
            Word bits(width, None);
            if (d.kind == Driver::Initial)
                continue;
            if (d.kind == Driver::Clocked && parts) {
                const auto* w = run(d)->find(s);
                for (size_t i = 0; w && i < width; ++i) {
                    if ((*w)[i] == leaves(pendings, Kind::Pending, s)[i])
                        continue; // left as it was
                    bits[i] = leaves(states, Kind::Register, s)[i];
                    writers[bits[i] >> 1] = &d;
                }
            } else if (d.kind == Driver::Clocked || d.kind == Driver::Unknown) {
                for (size_t i = 0; i < width; ++i)
                    if (d.covers(i))
                        bits[i] = d.kind == Driver::Clocked ? leaves(states, Kind::Register, s)[i]
                                                            : unknownBit("a signal without a modelled driver", &s, i);
            } else if (d.kind == Driver::Input) {
                bits = eval(*d.expr, nullptr);
                if (bits.size() != width)
                    bits = unknown(width, "a port connection", &s);
            } else {
                if (const auto* w = run(d)->find(s); w && w->size() == width) {
                    const auto hold = holds.find(&s), pending = pendings.find(&s);
                    for (size_t i = 0; i < width; ++i) // but not one that is left as it was
                        if ((hold == holds.end() || (*w)[i] != hold->second[i]) &&
                            (pending == pendings.end() || (*w)[i] != pending->second[i]))
                            bits[i] = (*w)[i];
                }
            }
            for (size_t i = 0; i < width; ++i) {
                if (bits[i] == None)
                    continue;
                const auto kind = d.kind != Driver::Clocked ? Assign : d.covers(i, true) ? Block : Loop;
                stored[i] = stored[i] && kind != Assign;
                if (out[i] == None || (by[i] == Loop && kind == Assign)) {
                    out[i] = bits[i];
                    by[i] = kind;
                } else if (by[i] != Assign || kind != Loop) {
                    out[i] = unknownBit(stored[i] ? Shared : "a signal with several drivers", &s, i);
                    by[i] = Block;
                }
            }
        }
        // Each driver has kept a word as wide as the signal, and there can be one for every bit.
        for (const auto& d : all)
            if (d.kind < Driver::Clocked)
                owners.at(d.owner).out.set(s, {});
        // Not even a declared value is safe here: something that is not followed may write the signal.
        for (size_t i = 0; i < width; ++i)
            if (out[i] == None)
                out[i] = unknownBit(attached.contains(&s) ? BlackBox : Undriven, &s, i);
        return out;
    }

    static const Expression* initializerOf(const ValueSymbol& s) {
        const auto* init = s.kind == SymbolKind::Variable ? s.getInitializer() : nullptr;
        // The value of an output that is declared in the port list belongs to the port.
        if (const auto* port = s.getFirstPortBackref();
            !init && port && port->port->direction == ArgumentDirection::Out)
            init = port->port->getInitializer();
        return init;
    }

    // The value of a signal before anything drives it; None for a bit without a constant one.
    const Word& startOf(const ValueSymbol& s) {
        const auto [it, added] = starts.try_emplace(&s, flatWidth(s.getType()), None);
        auto& out = it->second;
        if (!added)
            return out;
        auto take = [&](const Word& w, const Word* hold) {
            for (size_t i = 0; i < w.size() && i < out.size(); ++i)
                if (!hold || w[i] != (*hold)[i])
                    out[i] = BitGraph::isConstant(w[i]) ? w[i] : None;
        };
        const auto* init = initializerOf(s);
        if (init)
            take(eval(*init, nullptr), nullptr);
        if (const auto found = drivers.find(&s); found != drivers.end())
            for (const auto& d : found->second)
                if (d.kind == Driver::Initial)
                    if (const auto* written = run(d); written && written->find(s))
                        take(*written->find(s), &holds.at(&s));
        return out;
    }

    // Runs a driver and returns what it leaves in its targets, or null while it is running.
    const Vars* run(const Driver& d) {
        auto& owner = owners.at(d.owner);
        if (owner.state == Owner::Busy)
            return nullptr;
        if (owner.state == Owner::Done)
            return &owner.out;
        owner.state = Owner::Busy;
        struct Restore {
            Context& slot;
            Context saved;
            ~Restore() { slot = saved; }
        } restore{context, context};
        context = {.owner = &owner, .clocked = d.kind == Driver::Clocked};
        const auto size = g.size(), outer = std::exchange(limit, size + MaxBlock);
        Env env;
        if (!context.clocked)
            for (const auto* t : owner.targets)
                env.now.set(*t, d.kind == Driver::Combinational ? before(*t, d.owner) : idle(*t));
        const char* problem = nullptr;
        try {
            switch (d.kind) {
            // These read signals, also the other bits of their own target, and not a block's variables.
            case Driver::Continuous: {
                const auto& assign = d.owner->as<ContinuousAssignSymbol>().getAssignment().as<AssignmentExpression>();
                store(assign.left(), eval(assign.right(), nullptr), env, false);
                break;
            }
            case Driver::NetValue: {
                const auto& net = d.owner->as<NetSymbol>();
                env.now.set(net, eval(*net.getInitializer(), nullptr));
                break;
            }
            case Driver::InputParts:
                store(*d.owner->as<PortSymbol>().getInternalExpr(), eval(*d.expr, nullptr), env, false);
                break;
            case Driver::Output: {
                const auto& symbol = d.owner->as<PortSymbol>();
                const auto* parts = symbol.getInternalExpr();
                const auto port = parts ? eval(*parts, nullptr) : value(symbol.internalSymbol->as<ValueSymbol>());
                const auto& assign = d.expr->as<AssignmentExpression>();
                context.port = &port;
                store(assign.left(), eval(assign.right(), nullptr), env, false);
                break;
            }
            default: {
                const auto& body = d.owner->as<ProceduralBlockSymbol>().getBody();
                const auto* timed = body.as_if<TimedStatement>();
                context.body = d.kind == Driver::Combinational ? &body : nullptr;
                exec(timed ? timed->stmt : body, env);
            }
            }
        } catch (const Unsupported& e) {
            problem = e.what;
        }
        for (const auto* t : owner.targets) {
            const auto width = flatWidth(t->getType());
            if (!fits(width))
                continue;
            const auto* now = env.now.find(*t);
            const auto* later = env.later.find(*t);
            const char* what = problem;
            if (!what && owner.hidden.contains(t))
                what = "a write inside an expression or subroutine";
            if (!what && context.clocked && now && later)
                what = "a register with blocking and nonblocking writes";
            if (what)
                owner.out.set(*t, unknown(width, what, t));
            else if (later || now)
                owner.out.set(*t, later ? *later : *now);
        }
        limit = outer + (g.size() - size); // what one driver adds does not count for another
        owner.state = Owner::Done;
        return &owner.out;
    }

    // ── Statements ──

    void exec(const Statement& s, Env& env) {
        const Nested level(nesting);
        if (nesting > 4 * MaxNesting)
            throw Unsupported{"statements that are nested too deep"};
        if (g.size() + 4 > limit)
            throw Unsupported{"a block that is too large"};
        limit -= 4;
        if (const Bit returned = std::exchange(env.returned, False); returned != False) {
            branch({{returned, nullptr}}, &s, env);
            env.returned = g.either(returned, env.returned);
            return;
        }
        switch (s.kind) {
        case StatementKind::Empty:
        case StatementKind::EventTrigger: // a block that waits for the event is not modelled
        case StatementKind::ImmediateAssertion:
        case StatementKind::ConcurrentAssertion:
            return;
        case StatementKind::List:
            for (const auto* item : s.as<StatementList>().list)
                exec(*item, env);
            return;
        case StatementKind::Block:
            if (s.as<BlockStatement>().blockKind != StatementBlockKind::Sequential)
                throw Unsupported{"a fork block"};
            return exec(s.as<BlockStatement>().body, env);
        case StatementKind::ExpressionStatement:
            return effect(s.as<ExpressionStatement>().expr, env);
        case StatementKind::VariableDeclaration:
            return declare(s.as<VariableDeclStatement>().symbol, env);
        case StatementKind::Conditional: {
            const auto* c = &s.as<ConditionalStatement>();
            const bool full = c->check != UniquePriorityCheck::None; // which holds for every `else if` after it
            std::vector<std::pair<Bit, const Statement*>> arms{{all(c->conditions, &env), &c->ifTrue}};
            while (full && c->ifFalse && c->ifFalse->kind == StatementKind::Conditional) {
                c = &c->ifFalse->as<ConditionalStatement>();
                arms.emplace_back(all(c->conditions, &env), &c->ifTrue);
            }
            return branch(std::move(arms), c->ifFalse, env, full);
        }
        case StatementKind::Case: {
            const auto& c = s.as<CaseStatement>();
            const auto subject = eval(c.expr, &env);
            const bool inside = c.condition == CaseStatementCondition::Inside;
            const bool x = inside || c.condition == CaseStatementCondition::WildcardXOrZ;
            const bool z = x || c.condition == CaseStatementCondition::WildcardJustZ;
            std::vector<std::pair<Bit, const Statement*>> arms;
            for (const auto& item : c.items) {
                Bit when = False;
                for (const auto* e : item.expressions)
                    when = g.either(when, matches(c.expr, subject, *e, x, z, &env));
                arms.emplace_back(when, item.stmt);
            }
            if (caseMatches && !z && c.defaultCase && arms.size() >= 2 && arms.size() <= 1024)
                for (const auto& arm : arms)
                    if (!BitGraph::isConstant(arm.first))
                        caseMatches->insert(arm.first);
            return branch(std::move(arms), c.defaultCase, env, c.check != UniquePriorityCheck::None);
        }
        case StatementKind::ForLoop: {
            const auto& loop = s.as<ForLoopStatement>();
            for (const auto* variable : loop.loopVars)
                declare(*variable, env);
            for (const auto* init : loop.initializers)
                effect(*init, env);
            for (size_t n = 0;; ++n) {
                const Bit more = loop.stopExpr ? any(eval(*loop.stopExpr, &env)) : True;
                if (more == False || env.returned == True)
                    return;
                if (more != True)
                    throw Unsupported{"a loop without a constant bound"};
                if (n == MaxSteps)
                    throw Unsupported{"a loop with more than 4096 iterations"};
                exec(loop.body, env);
                const auto result = context.result ? *env.find(&Env::now, *context.result) : Word{};
                for (const auto* step : loop.steps)
                    effect(*step, env);
                if (env.returned != False) // the steps did not run
                    env.now.set(*context.result, choose(env.returned, result, *env.find(&Env::now, *context.result)));
            }
        }
        case StatementKind::ForeachLoop:
            return iterate(s.as<ForeachLoopStatement>(), 0, env);
        case StatementKind::Return:
            if (const auto* value = s.as<ReturnStatement>().expr)
                env.now.set(*context.result, eval(*value, &env));
            env.returned = True;
            return;
        default:
            throw Unsupported{"an unsupported statement"};
        }
    }

    // Runs a foreach loop: each dimension from its left bound to its right, the first one outermost.
    void iterate(const ForeachLoopStatement& loop, size_t depth, Env& env) {
        if (depth == loop.loopDims.size())
            return exec(loop.body, env);
        const auto& [range, index] = loop.loopDims[depth];
        if (!index)
            return iterate(loop, depth + 1, env);
        if (!range)
            throw Unsupported{"a loop without a constant bound"};
        const int step = range->left <= range->right ? 1 : -1;
        for (int64_t at = range->left; at != int64_t(range->right) + step; at += step) {
            env.now.set(*index, literal(slang::SVInt(32, uint64_t(at), true), index->getType()));
            iterate(loop, depth + 1, env);
        }
    }

    void declare(const VariableSymbol& s, Env& env) {
        // A static variable keeps its value; its initializer ran before time 0.
        // In a function, that is the value from any earlier call.
        const bool kept = s.lifetime == VariableLifetime::Static;
        if ((kept && !isLocal(s)) || !fits(flatWidth(s.getType())))
            return;
        env.now.set(s, s.getInitializer() && !kept ? eval(*s.getInitializer(), &env) : uninitialized(s, kept));
    }

    // What a variable holds before it is written: x, or 0 if its type has no x. One that is kept can have a
    // value from anywhere.
    Word uninitialized(const ValueSymbol& s, bool kept) {
        const auto width = flatWidth(s.getType());
        auto out = kept ? Word{} : literal(s.getType().getDefaultValue(), s.getType());
        if (out.size() != width)
            return unknown(width, "an uninitialized variable", &s);
        for (size_t i = 0; i < width; ++i)
            if (!BitGraph::isConstant(out[i]))
                out[i] = unknownBit("an uninitialized variable", &s, i, std::make_shared<Word>());
        return out;
    }

    // Whether the body tells all that a subroutine does, unlike that of a virtual or an imported one.
    static bool isPlain(const SubroutineSymbol& callee) { return !(callee.flags & ~MethodFlags::Static); }

    // Runs a function where it is called. Its writes to outside variables were found by Writes.
    Word run(const CallExpression& e, const SubroutineSymbol& callee, const Env* env) {
        const auto formals = callee.getArguments();
        if (!isPlain(callee) || !callee.returnValVar || nesting >= 2 * MaxNesting ||
            !std::ranges::all_of(formals, [](const auto* a) { return a->direction == ArgumentDirection::In; }))
            return {};
        if (scanned.insert(&callee).second) { // a parameter or an index can call it before a block does
            Writes own(*this, {Driver::Unknown, nullptr});
            callee.getBody().visit(own);
        }
        Env frame{env};
        frame.now.set(*callee.returnValVar,
                      uninitialized(*callee.returnValVar, callee.defaultLifetime == VariableLifetime::Static));
        for (size_t i = 0; i < formals.size(); ++i)
            frame.now.set(*formals[i], eval(*e.arguments()[i], env));
        const auto caller = context;
        context.result = callee.returnValVar;
        const Nested level(nesting, 20);
        bool done = true;
        try {
            exec(callee.getBody(), frame);
        } catch (const Unsupported&) {
            done = false;
        }
        context = caller;
        return done && !elusive.contains(callee.returnValVar) ? *frame.now.find(*callee.returnValVar) : Word{};
    }

    // An expression that is run for its effect. A write hidden in any other
    // kind of expression was found by Writes.
    void effect(const Expression& e, Env& env) {
        if (const auto* body = taskRegisterWrites(e))
            return exec(*body, env);
        if (const auto* assign = e.as_if<AssignmentExpression>()) {
            if (assign->timingControl && assign->timingControl->kind != TimingControlKind::Delay)
                throw Unsupported{"an event control inside an assignment"};
            Word old;
            const auto* outer = context.lvalue;
            if (assign->isCompound()) {
                old = current(assign->left(), env, false, env);
                context.lvalue = &old;
            }
            const auto rhs = eval(assign->right(), &env);
            context.lvalue = outer;
            store(assign->left(), rhs, env, assign->isNonBlocking());
        } else if (const auto* step = e.as_if<UnaryExpression>(); step && OpInfo::isLValue(step->op)) {
            const auto old = current(step->operand(), env, false, env);
            const bool up = step->op == UnaryOperator::Preincrement || step->op == UnaryOperator::Postincrement;
            store(step->operand(), add(old, Word(old.size(), up ? False : True), up ? True : False), env, false);
        }
    }

    // Runs the first arm whose condition holds, or `otherwise`; either can be empty. With `full`, the design
    // promises that something runs. A variable that would be a latch otherwise is then free.
    void branch(std::vector<std::pair<Bit, const Statement*>> arms, const Statement* otherwise, Env& env,
                bool full = false) {
        for (size_t i = 0; i < arms.size(); ++i)
            if (arms[i].first == True) {
                otherwise = arms[i].second;
                arms.resize(i);
            }
        // Only the inner true arm can overwrite a variable the outer arm leaves alone.
        const auto* nested =
            !full && arms.size() == 1 && otherwise ? otherwise->as_if<ConditionalStatement>() : nullptr;
        const bool loneElseIf = nested && !nested->ifFalse && nested->check == UniquePriorityCheck::None;
        Env result{&env};
        if (otherwise)
            exec(*otherwise, result);
        full &= !otherwise && context.body;
        Bit others = False; // whether one of the arms after this one runs
        for (size_t i = arms.size(); i-- > 0;) {
            if (arms[i].first == False)
                continue;
            Env arm{&env};
            if (arms[i].second)
                exec(*arms[i].second, arm);
            if (full) {
                loosen(arm, result, &Env::now, others);
                loosen(arm, result, &Env::later, others);
                others = g.either(others, arms[i].first);
            }
            merge(arms[i].first, arm, result, &Env::now, loneElseIf);
            merge(arms[i].first, arm, result, &Env::later, loneElseIf);
            result.returned = g.choose(arms[i].first, arm.returned, result.returned);
        }
        keep(result, env);
        env.returned = result.returned;
    }

    static void keep(const Env& layer, Env& env) {
        for (const auto& [s, w] : layer.now.all())
            env.now.set(*s, w);
        for (const auto& [s, w] : layer.later.all())
            env.later.set(*s, w);
    }

    Word current(const Env& env, Vars Env::* part, const ValueSymbol& s) {
        const auto* w = env.find(part, s);
        return w ? *w : idle(s);
    }

    // `no` becomes `when ? yes : no`; both are layers over the same values.
    void merge(Bit when, const Env& yes, Env& no, Vars Env::* part, bool loneElseIf) {
        for (const auto& [s, w] : (yes.*part).all())
            (no.*part).set(*s, choose(when, w, current(no, part, *s)));
        for (const auto& [s, w] : (no.*part).all())
            if (!(yes.*part).find(*s)) {
                Word previous = current(yes, part, *s);
                if (!loneElseIf || previous.size() != w.size()) {
                    (no.*part).set(*s, choose(when, previous, w));
                    continue;
                }
                // The default has one use in RTL. Preserve that single use by folding
                // the branch priority into the enable instead of duplicating its data.
                for (size_t i = 0; i < w.size(); ++i) {
                    const auto n = g.node(w[i]);
                    const Bit flip = w[i] & 1;
                    if (n.kind == Kind::Mux && (n.b == (previous[i] ^ flip) || n.c == (previous[i] ^ flip))) {
                        const bool keep = n.b == (previous[i] ^ flip);
                        const Bit enable = g.both(when ^ 1, n.a ^ Bit(keep));
                        previous[i] = g.choose(enable, (keep ? n.c : n.b) ^ flip, previous[i]);
                    } else {
                        previous[i] = g.choose(when, previous[i], w[i]);
                    }
                }
                (no.*part).set(*s, std::move(previous));
            }
    }

    // Frees the bits that an arm writes and `rest` leaves to a latch, except where one of the `others` runs.
    // The value of such a bit still comes from what the block reads.
    void loosen(const Env& arm, Env& rest, Vars Env::* part, Bit others) {
        for (const auto& [s, w] : (arm.*part).all()) {
            const auto hold = holds.find(s);
            auto left = current(rest, part, *s);
            for (size_t i = 0; hold != holds.end() && i < std::min(w.size(), left.size()); ++i)
                if (left[i] == hold->second[i] && w[i] != left[i])
                    left[i] = g.choose(others, left[i],
                                       unknownBit("a missing else or default branch", s, i, namesIn(*context.body)));
            (rest.*part).set(*s, std::move(left));
        }
    }

    // The signals that statements and expressions name, also in the functions that they call.
    struct Names {
        Impl& m;
        Word bits;
        bool known = true;                    // whether they can read nothing else
        std::unordered_set<const void*> seen; // what has been added

        void add(const ValueSymbol& symbol) {
            // An automatic variable has its value from the others.
            const auto& s = canonicalSignal(symbol);
            const bool temporary = (s.kind == SymbolKind::Variable || s.kind == SymbolKind::FormalArgument) &&
                                   s.as<VariableSymbol>().lifetime == VariableLifetime::Automatic;
            if (isConstant(s) || temporary || !seen.insert(&s).second)
                return;
            const auto w = m.read(s, nullptr);
            known &= !w.empty();
            bits.insert(bits.end(), w.begin(), w.end());
        }
        template <typename Node> void addFrom(const Node* node) {
            if (!node || !seen.insert(node).second)
                return;
            known &= !node->bad(); // what the visitor skips
            auto visitor = makeVisitor(
                [&](auto& self, const ValueExpressionBase& e) {
                    if (const auto* inner = modportValue(e))
                        inner->visit(self);
                    else
                        add(e.symbol);
                },
                [&](auto& self, const CallExpression& call) {
                    self.visitDefault(call);
                    const auto* callee = userSubroutine(call);
                    if (!callee || !seen.insert(callee).second)
                        return;
                    // A static function keeps its result from a call elsewhere.
                    known &= isPlain(*callee) && callee->defaultLifetime == VariableLifetime::Automatic &&
                             !skipsLogic(callee->getBody());
                    callee->getBody().visit(self);
                });
            node->visit(visitor);
        }
    };

    // The signals that a block names, or null if it can read others.
    const Reads& namesIn(const Statement& body) {
        const auto [it, added] = named.try_emplace(&body);
        if (!added)
            return it->second;
        Names names{*this};
        names.addFrom(&body);
        return named[&body] = names.known ? std::make_shared<Word>(std::move(names.bits)) : nullptr;
    }

    std::optional<Word> sources(const Word& leaves) {
        Names names{*this};
        for (const Bit x : leaves) {
            const auto [symbol, bit, what, reads] = g.leafOf(x);
            if (reads) {
                if (names.seen.insert(reads.get()).second)
                    names.bits.insert(names.bits.end(), reads->begin(), reads->end());
                continue;
            }
            const auto cells = attached.find(symbol);
            bool found = what == Undriven || cells != attached.end();
            names.known &= !found || !unresolved;
            const auto writes = drivers.find(symbol);
            for (size_t i = 0; writes != drivers.end() && i < writes->second.size(); ++i) {
                const auto& d = writes->second[i];
                if (!d.covers(bit))
                    continue;
                found = true;
                if (const auto* assign = d.owner->as_if<ContinuousAssignSymbol>()) {
                    names.addFrom(&assign->getAssignment());
                } else if (ValueSymbol::isKind(d.owner->kind)) {
                    names.addFrom(d.owner->as<ValueSymbol>().getInitializer());
                } else if (const auto* block = d.owner->as_if<ProceduralBlockSymbol>()) {
                    names.addFrom(&block->getBody());
                } else if (const auto* gate = d.owner->as_if<PrimitiveInstanceSymbol>()) {
                    for (const auto* pin : gate->getPortConnections())
                        names.addFrom(pin);
                } else if (const auto* alias = d.owner->as_if<NetAliasSymbol>()) {
                    for (const auto* net : alias->getNetReferences())
                        names.addFrom(net);
                } else if (const auto* port = d.owner->as_if<PortSymbol>()) {
                    names.addFrom(d.expr);
                    names.addFrom(port->getInternalExpr());
                    if (const auto* inner = port->internalSymbol; inner && ValueSymbol::isKind(inner->kind))
                        names.add(inner->as<ValueSymbol>());
                } else {
                    return std::nullopt;
                }
            }
            if (cells != attached.end())
                for (const auto* cell : cells->second)
                    for (const auto* pin : cell->getPortConnections())
                        if (!pin->bad()) // connected
                            names.addFrom(pin);
            if (!found || !names.known)
                return std::nullopt;
        }
        return settle(std::move(names.bits));
    }

    // The value to change; the indices in `e` have the values of `at`.
    Word current(const Expression& e, const Env& env, bool later, const Env& at) {
        if (const auto* value = modportValue(e))
            return current(*value, env, later, at);
        if (const auto* s = namedSignal(e)) {
            if (!later)
                return read(*s, &env);
            return current(env, &Env::later, *s);
        }
        return isSelect(e) ? pick(e, current(baseOf(e), env, later, at), &at) : Word{};
    }

    // Whether an assignment writes a bit twice, as `{v, v} = w` does. Tools disagree about which part counts.
    bool writesTwice(const Expression& lhs) {
        std::unordered_map<const ValueSymbol*, std::vector<Range>> seen;
        bool twice = false;
        eachTarget(lhs, [&](const Target& t) {
            auto& ranges = seen[t.symbol];
            twice |= !t.range.vague && std::ranges::any_of(ranges, [&](const Range& r) {
                return !r.vague && (r.covers(t.range.lo) || t.range.covers(r.lo));
            });
            ranges.push_back(t.range);
        });
        return twice;
    }

    // The indices in the target have the values of `before`, or else of `env`. A bit is written on its condition in
    // `when`, or always.
    void store(const Expression& lhs, const Word& w, Env& env, bool later, const Env* before = nullptr,
               const Word* when = nullptr) {
        const auto width = flatWidth(*lhs.type);
        if (!fits(width) || w.size() != width) {
            eachTarget(lhs, [&](const Target& t) {
                const auto all = flatWidth(t.symbol->getType());
                if (fits(all))
                    (later ? env.later : env.now).set(*t.symbol, unknown(all, "an unsupported assignment", t.symbol));
            });
            return;
        }
        if (const auto* value = modportValue(lhs)) {
            store(*value, w, env, later, before);
        } else if (const auto* s = namedSignal(lhs)) {
            (later ? env.later : env.now).set(*s, w);
        } else if (isSelect(lhs)) {
            const auto& base = baseOf(lhs);
            const auto size = flatWidth(*base.type);
            const auto at = places(lhs, before ? before : &env);
            // The bits that stay are read from the variable, not from a part of it: a word that an index selects
            // depends on all the others.
            const bool part = isSelect(base);
            auto whole = part && fits(size) ? Word(size, False) : current(base, env, later, before ? *before : env);
            if (whole.empty() || !at)
                return store(lhs, {}, env, later);
            Word written(size, False);
            for (const auto& place : at->list)
                for (size_t i = 0; i < width; ++i) {
                    const auto to = place.lo + int64_t(i);
                    const Bit here = when ? g.both(place.when, (*when)[i]) : place.when;
                    if (to < 0 || to >= int64_t(size) || here == False)
                        continue;
                    const Bit bit = place.sure ? w[i] : unknownBit("an index out of range");
                    const bool first = part && written[size_t(to)] == False;
                    whole[size_t(to)] = first ? bit : g.choose(here, bit, whole[size_t(to)]);
                    written[size_t(to)] = g.either(written[size_t(to)], here);
                }
            store(base, whole, env, later, before, part ? &written : nullptr);
        } else if (const auto parts = positionalOperands(lhs); !parts.empty()) {
            if (!before && writesTwice(lhs))
                return store(lhs, {}, env, later);
            Env written{&env};
            auto from = w.begin();
            for (size_t i = parts.size(); i-- > 0;) {
                const auto size = std::ptrdiff_t(flatWidth(*parts[i]->type));
                if (size > w.end() - from || lhs.type->getCanonicalType().kind == SymbolKind::UnpackedStructType)
                    return store(lhs, {}, env, later);
                store(*parts[i], Word(from, from + size), written, later, before ? before : &env);
                from += size;
            }
            keep(written, env);
        } else {
            store(lhs, {}, env, later);
        }
    }

    // ── Selects ──

    struct Place {
        Bit when;   // the index has the value that selects this place
        int64_t lo; // the lowest selected bit of the operand; bits can fall outside it
        bool sure = true;
    };
    struct Places {
        std::vector<Place> list;
        Word index;           // unless it is constant
        bool complete = true; // one of them always applies
    };

    std::optional<Places> places(const Expression& select, const Env* env, bool constant = false) {
        const auto& base = *baseOf(select).type;
        if (const auto* member = select.as_if<MemberAccessExpression>()) {
            const auto* field = member->member.as_if<FieldSymbol>();
            const auto& record = base.getCanonicalType();
            if (!field || (!record.isStruct() && !record.isPackedUnion()) || record.isTaggedUnion())
                return std::nullopt;
            return Places{{{True, int64_t(field->bitOffset)}}, {}};
        }
        if (!base.hasFixedRange() || !flatWidth(base))
            return std::nullopt;
        const auto range = base.getFixedRange();
        const auto stride = int64_t(flatWidth(base) / range.fullWidth());
        const auto count = int64_t(flatWidth(*select.type)) / stride;
        auto offset = [&](int64_t index) {
            return (range.isLittleEndian() ? index - range.lower() : range.upper() - index) * stride;
        };
        if (const auto* element = select.as_if<ElementSelectExpression>())
            return enumerate(element->selector(), range.lower(), range.upper(), offset, env, constant);
        const auto& part = select.as<RangeSelectExpression>();
        if (part.getSelectionKind() == RangeSelectionKind::Simple) {
            const auto left = integer(eval(part.left(), nullptr), part.left().type->isSigned());
            const auto right = integer(eval(part.right(), nullptr), part.right().type->isSigned());
            if (!left || !right)
                return std::nullopt;
            return Places{{{True, std::min(offset(*left), offset(*right))}}, {}};
        }
        // The selected elements are first, first +/- 1, and so on.
        const int64_t step = part.getSelectionKind() == RangeSelectionKind::IndexedUp ? count - 1 : 1 - count;
        return enumerate(
            part.left(), range.lower() - std::max<int64_t>(step, 0), range.upper() - std::min<int64_t>(step, 0),
            [&](int64_t index) { return std::min(offset(index), offset(index + step)); }, env, constant);
    }

    template <typename F>
    std::optional<Places> enumerate(const Expression& index, int64_t first, int64_t last, F&& offset, const Env* env,
                                    bool constant) {
        Word w;
        if (!constant)
            w = eval(index, env);
        else if (folded(index)) // `drivers` need not be complete for a constant
            if (w = eval(index, nullptr); !isConstant(w))
                w = literal(constantOf(index), *index.type);
        const bool isSigned = index.type->isSigned();
        if (w.empty())
            return std::nullopt;
        // Tools disagree on whether an unsigned index that wrapped below 0 selects a place there.
        const bool wraps = !isSigned && w.size() >= 32 && w[31] != False;
        if (const auto fixed = integer(w, isSigned); fixed && !wraps)
            return Places{{{True, offset(*fixed)}}, {}};
        if (last - first >= int64_t(MaxSteps))
            return std::nullopt;
        Places out{{}, w};
        for (auto v = first; v <= last; ++v) {
            const auto n = number(v, w.size());
            const bool sure = integer(n, isSigned) == v;
            if (!sure && !(wraps && v < 0))
                continue; // the index is too narrow to have this value
            if (const Bit when = equal(w, n); when != False)
                out.list.push_back({when, offset(v), sure});
        }
        const auto varying = std::ranges::count_if(w, [](Bit b) { return !BitGraph::isConstant(b); });
        out.complete = varying < 20 && out.list.size() == size_t(1) << varying;
        return out;
    }

    // The bits of a variable that belong to the bits `part` of one of its selects.
    std::vector<bool> widen(const Expression& select, std::vector<bool> part) {
        if (const auto* value = modportValue(select))
            return widen(*value, std::move(part));
        if (!isSelect(select) || part.empty())
            return part;
        const auto& base = baseOf(select);
        std::vector<bool> whole(flatWidth(*base.type));
        const auto at = places(select, nullptr, true);
        const bool fixed = at && at->list.size() == 1;
        if (!fixed && select.kind != ExpressionKind::ElementSelect)
            whole.assign(whole.size(), true);
        else
            for (auto lo = fixed ? at->list[0].lo : 0; lo < int64_t(whole.size()); lo += int64_t(part.size())) {
                for (size_t i = 0; i < part.size(); ++i)
                    if (const auto to = lo + int64_t(i); part[i] && to >= 0 && to < int64_t(whole.size()))
                        whole[size_t(to)] = true;
                if (fixed)
                    break;
            }
        return widen(base, std::move(whole));
    }

    Word pick(const Expression& select, const Word& whole, const Env* env) {
        const auto at = places(select, env);
        const auto width = flatWidth(*select.type);
        if (whole.empty() || !at || !fits(width))
            return {};
        // Any value that comes from the index and the operand.
        Reads reads;
        auto outside = [&] {
            if (!reads) {
                auto all = at->index;
                all.insert(all.end(), whole.begin(), whole.end());
                reads = std::make_shared<const Word>(std::move(all));
            }
            return unknownBit("an index out of range", nullptr, 0, reads);
        };
        Word out;
        if (!at->complete || at->list.empty())
            std::generate_n(std::back_inserter(out), width, outside);
        for (const auto& place : at->list) {
            Word part;
            for (size_t i = 0; i < width; ++i) {
                const auto from = place.lo + int64_t(i);
                part.push_back(place.sure && from >= 0 && from < int64_t(whole.size()) ? whole[size_t(from)]
                                                                                       : outside());
            }
            out = out.empty() ? part : choose(place.when, part, out);
        }
        return out;
    }

    // ── Words ──

    static Word number(int64_t value, size_t width) {
        Word out(width);
        for (size_t i = 0; i < width; ++i)
            out[i] = Bit(value >> std::min<size_t>(i, 63) & 1);
        return out;
    }

    static std::optional<int64_t> integer(const Word& w, bool isSigned) {
        if (w.empty() || !std::ranges::all_of(w, BitGraph::isConstant))
            return std::nullopt;
        const Bit fill = isSigned ? w.back() : False;
        int64_t out = 0;
        for (size_t i = 0; i < std::max<size_t>(w.size(), 64); ++i) {
            const Bit bit = i < w.size() ? w[i] : fill;
            if (i < 63)
                out |= int64_t(bit) << i;
            else if (bit != fill || (i == 63 && !isSigned && bit))
                return std::nullopt; // does not fit
            else if (i == 63 && bit)
                out |= INT64_MIN;
        }
        return out;
    }

    static Word resize(Word w, size_t width, bool isSigned) {
        const Bit fill = isSigned && !w.empty() ? w.back() : False;
        w.resize(width, fill);
        return w;
    }

    Word invert(Word w) const {
        for (auto& bit : w)
            bit = BitGraph::invert(bit);
        return w;
    }

    Bit any(const Word& w) {
        if (w.empty())
            return unknownBit("an unsupported condition");
        Bit out = False;
        for (const Bit bit : w)
            out = g.either(out, bit);
        return out;
    }

    Bit equal(const Word& a, const Word& b) {
        Bit out = True;
        for (size_t i = 0; i < a.size(); ++i)
            out = g.both(out, BitGraph::invert(g.differ(a[i], b[i])));
        return out;
    }

    Bit less(const Word& a, const Word& b, bool isSigned) {
        Bit out = False;
        for (size_t i = 0; i < a.size(); ++i)
            out = g.choose(g.differ(a[i], b[i]), isSigned && i + 1 == a.size() ? a[i] : b[i], out);
        return out;
    }

    Word choose(Bit when, const Word& yes, const Word& no) {
        if (yes.size() != no.size())
            return {};
        Word out;
        out.reserve(yes.size());
        for (size_t i = 0; i < yes.size(); ++i)
            out.push_back(g.choose(when, yes[i], no[i]));
        return out;
    }

    Word add(const Word& a, const Word& b, Bit carry) {
        Word out;
        out.reserve(a.size());
        for (size_t i = 0; i < a.size(); ++i) {
            const Bit half = g.differ(a[i], b[i]);
            out.push_back(g.differ(half, carry));
            carry = g.choose(half, carry, a[i]);
        }
        return out;
    }

    Word shift(Word w, const Word& amount, bool left, Bit fill) {
        for (size_t k = 0; k < amount.size(); ++k) {
            Word moved(w.size(), fill);
            const size_t by = k < 32 ? size_t(1) << k : w.size();
            for (size_t i = by; i < w.size(); ++i)
                (left ? moved[i] : moved[i - by]) = left ? w[i - by] : w[i];
            w = choose(amount[k], moved, w);
        }
        return w;
    }

    Word multiply(const Word& a, const Word& b) {
        auto varying = [](const Word& w) {
            return std::ranges::count_if(w, [](Bit bit) { return !BitGraph::isConstant(bit); });
        };
        if (varying(a) * varying(b) > 1024)
            return {};
        Word sum(a.size(), False);
        for (size_t i = 0; i < b.size(); ++i) {
            Word part(a.size(), False);
            for (size_t j = i; j < a.size(); ++j)
                part[j] = g.both(b[i], a[j - i]);
            sum = add(sum, part, False);
        }
        return sum;
    }

    // ── Expressions ──

    Word literal(const ConstantValue& value, const Type& type) {
        const auto& t = type.getCanonicalType();
        Word out;
        if (t.isIntegral()) {
            if (!value.isInteger() || value.integer().getBitWidth() != t.getBitWidth())
                return {};
            for (int32_t i = 0; i < int32_t(t.getBitWidth()); ++i) {
                const auto bit = value.integer()[i];
                out.push_back(bit.isUnknown() ? unknownBit("an x or z value", nullptr, 0, std::make_shared<Word>())
                                              : Bit(bit.value));
            }
            return out;
        }
        if (!value.isUnpacked())
            return {};
        const auto elements = value.elements();
        auto append = [&](size_t index, const Type& part) {
            const auto w = index < elements.size() ? literal(elements[index], part) : Word{};
            out.insert(out.end(), w.begin(), w.end());
            return !w.empty();
        };
        if (const auto* array = t.as_if<FixedSizeUnpackedArrayType>()) {
            for (size_t i = elements.size(); i-- > 0;) // elements run from the left
                if (!append(i, array->elementType))
                    return {};
        } else if (const auto* record = t.as_if<UnpackedStructType>()) {
            for (size_t i = 0; i < record->fields.size(); ++i)
                if (!append(i, record->fields[i]->getType()))
                    return {};
        }
        return out;
    }

    Word read(const ValueSymbol& symbol, const Env* env) {
        const auto& s = canonicalSignal(symbol);
        if (elusive.contains(&s) || (env && context.owner && context.owner->hidden.contains(&s)))
            return unknown(flatWidth(s.getType()), "a write inside an expression or subroutine", &s);
        if (const auto* w = env ? env->find(&Env::now, s) : nullptr)
            return *w;
        if (bindings)
            throw Unsupported{"a read before a blocking assignment"};
        return value(s);
    }

    Word eval(const Expression& e, const Env* env) {
        const auto width = flatWidth(*e.type);
        if (!fits(width))
            return {};
        const Nested level(nesting);
        if (nesting > 4 * MaxNesting)
            return unknown(width, "an expression that is nested too deep");
        return finishEval(e, env, width, compute(e, env));
    }

    Word finishEval(const Expression& e, const Env* env, size_t width, Word out) {
        // shortcut: slang's constant comes last because it also loses the sign of an element or a result
        // that it extends; it still does where only slang can fold the expression around one
        if (const auto* known = e.getConstant(); known && !(out.size() == width && isConstant(out)) && !isMisread(e))
            if (auto w = literal(*known, *e.type); !w.empty())
                out = std::move(w);
        if (out.size() != width && bindings)
            throw Unsupported{"an incomplete expression"};
        if (out.size() != width)
            out = opaque(e, env, width);
        return out;
    }

    // Evaluates what gave a parameter its value, because slang's value can be wrong.
    // shortcut: a pattern with index keys in -G keeps slang's order, as in the generate blocks it decides
    Word constant(const ParameterSymbol& p) {
        if (const auto it = parameters.find(&p); it != parameters.end())
            return it->second;
        const auto by = overrides.find(&p);
        const auto* source = by == overrides.end() ? p.getInitializer() : by->second;
        const auto size = g.size(), outer = std::exchange(limit, size + MaxBlock);
        auto out = source ? eval(*source, nullptr) : Word{};
        limit = outer + (g.size() - size);
        if ((out.size() != flatWidth(p.getType()) || !isConstant(out)) && !(source && isMisread(*source)))
            out = literal(p.getValue(), p.getType());
        if (isConstant(out))
            parameters.emplace(&p, out);
        return out;
    }

    // An expression that is not modelled: any value, computed from the signals it names.
    Word opaque(const Expression& e, const Env* env, size_t width) {
        auto reads = std::make_shared<Word>();
        bool known = true;
        auto take = [&](const Word& w) {
            known &= !w.empty();
            reads->insert(reads->end(), w.begin(), w.end());
        };
        auto add = [&](const ValueSymbol& s) {
            if (!isConstant(s))
                take(read(s, env));
        };
        const char* what = "an unsupported expression";
        auto visitor = makeVisitor(
            [&](auto&, const LValueReferenceExpression&) { take(context.lvalue ? *context.lvalue : Word()); },
            [&](auto&, const EmptyArgumentExpression&) { take(context.port ? *context.port : Word()); },
            [&](auto& self, const ValueExpressionBase& v) {
                if (const auto* value = modportValue(v))
                    value->visit(self);
                else
                    add(v.symbol);
            },
            [&](auto& self, const CallExpression& call) {
                self.visitDefault(call);
                what = "a function call";
                // The body can read any signal of its scope.
                known &= call.isSystemCall();
            });
        e.visit(visitor);
        return unknown(width, what, nullptr, known ? Reads(std::move(reads)) : nullptr);
    }

    Bit all(const auto& conditions, const Env* env) {
        Bit out = True;
        for (const auto& c : conditions)
            out = g.both(out, c.pattern ? unknownBit("a pattern match") : any(eval(*c.expr, env)));
        return out;
    }

    // Whether a value equals a case item or lies in an `inside` range. An
    // unknown bit of a constant item matches anything where it is a wildcard.
    Bit matches(const Expression& subject, const Word& value, const Expression& item, bool x, bool z, const Env* env) {
        if (const auto* range = item.as_if<ValueRangeExpression>()) {
            const auto low = eval(range->left(), env), high = eval(range->right(), env);
            if (range->rangeKind != ValueRangeKind::Simple || value.empty() || low.size() != value.size() ||
                high.size() != value.size())
                return unknownBit("an unsupported range");
            const bool isSigned =
                subject.type->isSigned() && range->left().type->isSigned() && range->right().type->isSigned();
            return g.both(BitGraph::invert(less(value, low, isSigned)), BitGraph::invert(less(high, value, isSigned)));
        }
        if (x || z) {
            const auto pattern = constantOf(item);
            if (pattern.isInteger() && pattern.integer().hasUnknown() &&
                pattern.integer().getBitWidth() == value.size()) {
                Bit out = True;
                for (size_t i = 0; i < value.size(); ++i) {
                    const auto bit = pattern.integer()[int32_t(i)];
                    if (bit.isUnknown() ? bit.value == slang::logic_t::z.value ? z : x : false)
                        continue;
                    out = g.both(out, bit.isUnknown()
                                          ? unknownBit("an x or z value", nullptr, 0, std::make_shared<Word>())
                                          : BitGraph::invert(g.differ(value[i], Bit(bit.value))));
                }
                return out;
            }
        }
        // `inside` compares with each element of an array.
        const auto* element = item.type.get();
        while (element->isUnpackedArray())
            element = element->getArrayElementType();
        const auto other = eval(item, env);
        if (value.empty() || other.empty() || flatWidth(*element) != value.size())
            return unknownBit("an unsupported comparison");
        Bit out = False;
        for (auto at = other.begin(); at != other.end(); at += std::ptrdiff_t(value.size()))
            out = g.either(out, equal(value, Word(at, at + std::ptrdiff_t(value.size()))));
        return out;
    }

    Word compute(const Expression& e, const Env* env) {
        switch (e.kind) {
        case ExpressionKind::IntegerLiteral:
        case ExpressionKind::UnbasedUnsizedIntegerLiteral:
        case ExpressionKind::StringLiteral:
            return literal(constantOf(e), *e.type);
        case ExpressionKind::NamedValue:
        case ExpressionKind::HierarchicalValue: {
            if (const auto* value = modportValue(e))
                return eval(*value, env);
            const auto& s = canonicalSignal(e.as<ValueExpressionBase>().symbol);
            if (const auto* parameter = s.as_if<ParameterSymbol>())
                return bindings ? literal(parameter->getValue(), *e.type) : constant(*parameter);
            if (const auto* enumerator = s.as_if<EnumValueSymbol>())
                return literal(enumerator->getValue(), *e.type);
            if (bindings) {
                if (const auto* written = env ? env->find(&Env::now, s) : nullptr)
                    return *written;
                const auto it = bindings->find(&e);
                if (it == bindings->end())
                    throw Unsupported{"an unbound expression"};
                return it->second;
            }
            return read(s, env);
        }
        case ExpressionKind::Conversion:
            return convert(e.as<ConversionExpression>(), env);
        case ExpressionKind::UnaryOp:
            return unary(e.as<UnaryExpression>(), env);
        case ExpressionKind::BinaryOp:
            return binary(e.as<BinaryExpression>(), env);
        case ExpressionKind::ConditionalOp: {
            const auto& c = e.as<ConditionalExpression>();
            const Bit when = all(c.conditions, env);
            if (BitGraph::isConstant(when))
                return eval(when ? c.left() : c.right(), env);
            return choose(when, eval(c.left(), env), eval(c.right(), env));
        }
        case ExpressionKind::Inside: {
            const auto& in = e.as<InsideExpression>();
            const auto subject = eval(in.left(), env);
            Bit out = False;
            for (const auto* item : in.rangeList())
                out = g.either(out, matches(in.left(), subject, *item, true, true, env));
            return {out};
        }
        case ExpressionKind::Concatenation: {
            Word out;
            const auto parts = e.as<ConcatenationExpression>().operands();
            for (size_t i = parts.size(); i-- > 0;) {
                if (parts[i]->type->isVoid()) // {0{x}}
                    continue;
                const auto w = eval(*parts[i], env);
                if (w.empty())
                    return {};
                out.insert(out.end(), w.begin(), w.end());
            }
            return out;
        }
        case ExpressionKind::Replication: {
            const auto w = eval(e.as<ReplicationExpression>().concat(), env);
            Word out;
            while (!w.empty() && out.size() < flatWidth(*e.type))
                out.insert(out.end(), w.begin(), w.end());
            return out;
        }
        case ExpressionKind::SimpleAssignmentPattern:
        case ExpressionKind::StructuredAssignmentPattern:
        case ExpressionKind::ReplicatedAssignmentPattern:
            return pattern(e, env);
        case ExpressionKind::ElementSelect:
        case ExpressionKind::RangeSelect:
        case ExpressionKind::MemberAccess:
            return pick(e, eval(baseOf(e), env), env);
        case ExpressionKind::Call: {
            const auto& call = e.as<CallExpression>();
            const auto name = call.getSubroutineName();
            if (call.isSystemCall() && (name == "$signed" || name == "$unsigned") && call.arguments().size() == 1)
                return eval(*call.arguments()[0], env);
            if (call.isSystemCall() && (name == "and" || name == "or" || name == "xor"))
                return arrayReduction(call, env);
            if (call.isSystemCall() &&
                (name == "$onehot" || name == "$onehot0" || name == "$countones" || name == "$countbits"))
                return bitCount(call, env);
            if (call.isSystemCall() && (name == "next" || name == "prev") && call.arguments()[0]->type->isEnum())
                return enumerator(call, name == "next", env);
            const auto* callee = userSubroutine(call);
            auto out = callee ? run(call, *callee, env) : Word{};
            if (!isConstant(out))
                if (auto w = literal(constantOf(e), *e.type); !w.empty()) // also a query such as $bits
                    out = std::move(w);
            return out;
        }
        case ExpressionKind::MinTypMax:
            return eval(e.as<MinTypMaxExpression>().selected(), env);
        case ExpressionKind::EmptyArgument:
            return context.port ? *context.port : Word{};
        case ExpressionKind::LValueReference:
            return context.lvalue ? *context.lvalue : Word{};
        default:
            return {};
        }
    }

    Word bitCount(const CallExpression& call, const Env* env) {
        const auto args = call.arguments();
        const auto name = call.getSubroutineName();
        if (args.size() != (name == "$countbits" ? 2u : 1u) || !args[0]->type->isIntegral() ||
            flatWidth(*args[0]->type) > MaxSteps)
            return {};
        bool zeros = false;
        if (name == "$countbits") {
            const auto control = constantOf(*args[1]);
            if (!control.isInteger() || control.integer().getBitWidth() != 1 || control.integer().hasUnknown())
                return {};
            zeros = !control.integer().countOnes();
        }
        // X and Z count as neither zero nor one. Do not substitute arbitrary
        // binary values for them, even through a wire or an unresolved driver.
        auto bits = eval(*args[0], env);
        if (!resolved(bits, MaxWidth))
            return {};
        if (zeros)
            bits = invert(std::move(bits));
        const bool hot = name == "$onehot" || name == "$onehot0";
        if (hot && std::ranges::count(bits, True) > 1)
            return {False};

        // A subtree with n inputs needs only bit_width(n) sum bits.
        auto sum = [&](auto&& self, size_t first, size_t n) -> Word {
            if (n == 1)
                return {bits[first]};
            auto left = self(self, first, n / 2);
            auto right = self(self, first + n / 2, n - n / 2);
            left.resize(std::bit_width(n), False);
            right.resize(left.size(), False);
            return add(left, right, False);
        };
        auto count = sum(sum, 0, bits.size());
        if (hot) {
            const Bit low = std::exchange(count.front(), False);
            const Bit atMostOne = BitGraph::invert(any(count));
            return {name == "$onehot0" ? atMostOne : g.both(atMostOne, low)};
        }
        count.resize(flatWidth(*call.type), False);
        return count;
    }

    Word arrayReduction(const CallExpression& call, const Env* env) {
        // A with-clause can change each item's width and read unrelated signals.
        if (call.arguments().size() != 1 || std::get<1>(call.subroutine).getIteratorInfo().first)
            return {};
        const auto& arg = *call.arguments()[0];
        const auto* array = arg.type->getCanonicalType().as_if<FixedSizeUnpackedArrayType>();
        const auto width = flatWidth(*call.type);
        if (!array || !array->elementType.isIntegral() || !fits(width) || width != flatWidth(array->elementType))
            return {};
        auto bits = eval(arg, env);
        if (bits.size() != width * array->range.fullWidth())
            return {};
        const auto name = call.getSubroutineName();
        const auto op = name == "and" ? &BitGraph::both : name == "or" ? &BitGraph::either : &BitGraph::differ;
        // Pair whole elements to avoid a linear-depth cone on large arrays.
        for (size_t span = width; span < bits.size(); span *= 2)
            for (size_t base = 0; base + span < bits.size(); base += 2 * span)
                for (size_t i = base; i < base + width; ++i)
                    bits[i] = (g.*op)(bits[i], bits[i + span]);
        bits.resize(width);
        return bits;
    }

    // The enumerator that comes some steps after a value or before it, in a circle. Any other value gives the
    // default of the type.
    Word enumerator(const CallExpression& call, bool forward, const Env* env) {
        const auto args = call.arguments();
        const auto subject = eval(*args[0], env);
        const auto steps = args.size() > 1 ? integer(eval(*args[1], env), args[1]->type->isSigned()) : 1;
        std::vector<Word> all;
        for (const auto& value : args[0]->type->getCanonicalType().as<EnumType>().values())
            all.push_back(literal(value.getValue(), *call.type));
        if (subject.empty() || !steps || all.empty())
            return {};
        const auto count = int64_t(all.size()), by = *steps % count;
        auto out = literal(call.type->getDefaultValue(), *call.type);
        for (int64_t i = 0; i < count; ++i)
            out = choose(equal(subject, all[size_t(i)]), all[size_t((i + (forward ? by : count - by)) % count)], out);
        return out;
    }

    // A flat copy keeps the order of the bits only without unpacked structs,
    // whose first field is the lowest here and the highest in a bit stream.
    static bool streams(const Type& type) {
        const auto& t = type.getCanonicalType();
        if (const auto* array = t.as_if<FixedSizeUnpackedArrayType>())
            return streams(array->elementType);
        return t.isIntegral();
    }

    Word convert(const ConversionExpression& e, const Env* env) {
        const auto &from = *e.operand().type, &to = *e.type;
        const auto w = eval(e.operand(), env);
        if (w.empty() || from.isMatching(to))
            return w;
        if (from.isIntegral() && to.isIntegral())
            return resize(w, to.getBitWidth(),
                          e.conversionKind == ConversionKind::Propagated ? to.isSigned() : from.isSigned());
        return from.isEquivalent(to) || (streams(from) && streams(to) && w.size() == flatWidth(to)) ? w : Word{};
    }

    Word pattern(const Expression& e, const Env* env) {
        const auto& t = e.type->getCanonicalType();
        size_t copies = 1;
        if (const auto* repeated = e.as_if<ReplicatedAssignmentPatternExpression>()) {
            const auto n = integer(eval(repeated->count(), env), repeated->count().type->isSigned());
            if (!n || *n < 0 || *n > int64_t(MaxWidth))
                return {};
            copies = size_t(*n);
        }
        std::vector<Word> words;
        for (const auto* part : svlens::inDeclarationOrder(e, positionalOperands(e)))
            words.push_back(eval(*part, env));
        // The first element is on top, except in an unpacked struct.
        if (t.kind != SymbolKind::UnpackedStructType)
            std::ranges::reverse(words);
        Word out;
        for (size_t i = 0; i < copies; ++i)
            for (const auto& w : words)
                out.insert(out.end(), w.begin(), w.end());
        return std::ranges::any_of(words, &Word::empty) ? Word{} : out;
    }

    Word unary(const UnaryExpression& e, const Env* env) {
        const auto w = eval(e.operand(), env);
        if (w.empty())
            return {};
        auto reduce = [&](Bit start, auto&& op) {
            Bit out = start;
            for (const Bit bit : w)
                out = op(out, bit);
            return out;
        };
        const auto parity = [&](Bit a, Bit b) { return g.differ(a, b); };
        const auto conjunction = [&](Bit a, Bit b) { return g.both(a, b); };
        switch (e.op) {
        case UnaryOperator::Plus:
            return w;
        case UnaryOperator::Minus:
            return add(invert(w), Word(w.size(), False), True);
        case UnaryOperator::BitwiseNot:
            return invert(w);
        case UnaryOperator::BitwiseAnd:
            return {reduce(True, conjunction)};
        case UnaryOperator::BitwiseNand:
            return {BitGraph::invert(reduce(True, conjunction))};
        case UnaryOperator::BitwiseOr:
            return {any(w)};
        case UnaryOperator::BitwiseNor:
        case UnaryOperator::LogicalNot:
            return {BitGraph::invert(any(w))};
        case UnaryOperator::BitwiseXor:
            return {reduce(False, parity)};
        case UnaryOperator::BitwiseXnor:
            return {reduce(True, parity)};
        default:
            return {};
        }
    }

    Word binary(const BinaryExpression& e, const Env* env) {
        // Both operands can contain deep trees. An empty word is a valid
        // evaluation result, so track whether the left operand ran separately.
        struct Frame {
            const BinaryExpression* op;
            std::optional<Word> left;
        };
        slang::SmallVector<Frame, 4> stack;
        stack.push_back({&e, std::nullopt});
        for (;;) {
            const auto& parent = stack.back();
            const auto& operand = parent.left ? parent.op->right() : parent.op->left();
            const auto* child = operand.as_if<BinaryExpression>();
            // eval already charged the root. Hand width and depth failures
            // back to eval so they produce exactly the usual fallback.
            if (child && nesting + int(stack.size()) <= 4 * MaxNesting && fits(flatWidth(*child->type))) {
                stack.push_back({child, std::nullopt});
                continue;
            }
            Word value;
            {
                const Nested levels(nesting, int(stack.size()) - 1);
                value = eval(operand, env);
            }
            while (stack.back().left) {
                const Nested levels(nesting, int(stack.size()) - 1);
                const auto& op = *stack.back().op;
                value = applyBinary(op, env, *stack.back().left, value);
                if (stack.size() == 1)
                    return value;
                value = finishEval(op, env, flatWidth(*op.type), std::move(value));
                stack.pop_back();
            }
            stack.back().left = std::move(value);
        }
    }

    Word applyBinary(const BinaryExpression& e, const Env* env, const Word& a, const Word& b) {
        if (a.empty() || b.empty())
            return {};
        const bool isSigned = e.left().type->isSigned() && e.right().type->isSigned();
        auto bitwise = [&](auto&& op) {
            Word out;
            for (size_t i = 0; i < a.size() && a.size() == b.size(); ++i)
                out.push_back(op(a[i], b[i]));
            return out;
        };
        const auto low = [&](bool swapped) {
            return a.size() != b.size() ? Word{} : Word{swapped ? less(b, a, isSigned) : less(a, b, isSigned)};
        };
        const auto same = [&] { return a.size() != b.size() ? Word{} : Word{equal(a, b)}; };
        switch (e.op) {
        case BinaryOperator::Add:
            return a.size() == b.size() ? add(a, b, False) : Word{};
        case BinaryOperator::Subtract:
            return a.size() == b.size() ? add(a, invert(b), True) : Word{};
        case BinaryOperator::Multiply:
            return a.size() == b.size() ? multiply(a, b) : Word{};
        case BinaryOperator::Divide:
        case BinaryOperator::Mod:
            return divide(a, b, isSigned, e.op == BinaryOperator::Mod);
        case BinaryOperator::Power: {
            if (integer(a, e.left().type->isSigned()) != 2)
                return {};
            const auto power = shift(number(1, a.size()), b, true, False);
            return e.right().type->isSigned() ? choose(b.back(), Word(a.size(), False), power) : power;
        }
        case BinaryOperator::BinaryAnd:
            return bitwise([&](Bit x, Bit y) { return g.both(x, y); });
        case BinaryOperator::BinaryOr:
            return bitwise([&](Bit x, Bit y) { return g.either(x, y); });
        case BinaryOperator::BinaryXor:
            return bitwise([&](Bit x, Bit y) { return g.differ(x, y); });
        case BinaryOperator::BinaryXnor:
            return bitwise([&](Bit x, Bit y) { return BitGraph::invert(g.differ(x, y)); });
        case BinaryOperator::Equality:
        case BinaryOperator::CaseEquality:
            return same();
        case BinaryOperator::Inequality:
        case BinaryOperator::CaseInequality:
            return invert(same());
        case BinaryOperator::WildcardEquality:
            return {matches(e.left(), a, e.right(), true, true, env)};
        case BinaryOperator::WildcardInequality:
            return {BitGraph::invert(matches(e.left(), a, e.right(), true, true, env))};
        case BinaryOperator::LessThan:
            return low(false);
        case BinaryOperator::GreaterThan:
            return low(true);
        case BinaryOperator::GreaterThanEqual:
            return invert(low(false));
        case BinaryOperator::LessThanEqual:
            return invert(low(true));
        case BinaryOperator::LogicalAnd:
            return {g.both(any(a), any(b))};
        case BinaryOperator::LogicalOr:
            return {g.either(any(a), any(b))};
        case BinaryOperator::LogicalImplication:
            return {g.either(BitGraph::invert(any(a)), any(b))};
        case BinaryOperator::LogicalEquivalence:
            return {BitGraph::invert(g.differ(any(a), any(b)))};
        case BinaryOperator::LogicalShiftLeft:
        case BinaryOperator::ArithmeticShiftLeft:
            return shift(a, b, true, False);
        case BinaryOperator::LogicalShiftRight:
            return shift(a, b, false, False);
        case BinaryOperator::ArithmeticShiftRight:
            return shift(a, b, false, e.left().type->isSigned() ? a.back() : False);
        default:
            return {};
        }
    }

    Word divide(const Word& a, const Word& b, bool isSigned, bool rest) {
        // Even without a fixed one, correlated bits can exclude zero (e.g. x ? x : 1).
        // Never introduce a quotient if any input can cause division by zero.
        if (a.size() != b.size())
            return {};
        if (std::ranges::find(b, True) == b.end()) {
            if (b.size() > 32)
                return {};
            const auto nonzero = any(b);
            if (requiredTrue)
                requiredTrue->push_back(nonzero);
            else if (!g.alwaysTrue(nonzero))
                return {};
        }
        if (const auto by = integer(b, isSigned); by && *by > 0) {
            if (const auto value = integer(a, isSigned))
                return number(rest ? *value % *by : *value / *by, a.size());
            if (!isSigned && std::has_single_bit(uint64_t(*by))) {
                const auto shift = std::ptrdiff_t(std::countr_zero(uint64_t(*by)));
                return resize(rest ? Word(a.begin(), a.begin() + shift) : Word(a.begin() + shift, a.end()), a.size(),
                              false);
            }
        }

        // Restoring division costs quadratically many gates. Work on unsigned
        // magnitudes so negative quotients round toward zero at the RTL width.
        if (a.size() > 32)
            return {};
        auto negateIf = [&](Bit sign, const Word& value) {
            return sign == False ? value : choose(sign, add(invert(value), Word(a.size(), False), True), value);
        };
        const Bit lhsSign = isSigned ? a.back() : False, rhsSign = isSigned ? b.back() : False;
        const auto dividend = negateIf(lhsSign, a), divisor = negateIf(rhsSign, b);
        const auto complement = invert(divisor);
        Word quotient(a.size()), remainder(a.size(), False);
        for (size_t i = a.size(); i-- > 0;) {
            std::move_backward(remainder.begin(), remainder.end() - 1, remainder.end());
            remainder[0] = dividend[i];
            quotient[i] = BitGraph::invert(less(remainder, divisor, false));
            remainder = choose(quotient[i], add(remainder, complement, True), remainder);
        }
        return rest ? negateIf(lhsSign, remainder) : negateIf(g.differ(lhsSign, rhsSign), quotient);
    }

    // ── Registers ──

    // Only a bit that a single clocked block writes has a Register leaf.
    const Driver& writerOf(Bit leaf) {
        auto& writer = writers[leaf >> 1];
        const auto& [symbol, bit, what, reads] = g.leafOf(leaf);
        if (!writer)
            writer = &*std::ranges::find_if(drivers.at(symbol), [bit = bit](const Driver& d) {
                return d.kind == Driver::Clocked && d.covers(bit);
            });
        return *writer;
    }

    bool visitLeaves(Word todo, const auto& visit, size_t budget = MaxNodes) {
        std::unordered_set<Bit> seen;
        while (!todo.empty()) {
            const Bit x = todo.back() & ~Bit(1);
            todo.pop_back();
            if (!seen.insert(x).second)
                continue;
            if (seen.size() > budget)
                return false;
            if (const auto& n = g.node(x); BitGraph::isLeaf(n)) {
                if (!visit(x))
                    return false;
            } else if (n.kind != Kind::Constant)
                todo.insert(todo.end(), {n.a, n.b, n.c});
        }
        return true;
    }

    bool resolved(Word bits, size_t budget) {
        return !bits.empty() && visitLeaves(
                                    std::move(bits),
                                    [&](Bit bit) {
                                        const auto kind = g.node(bit).kind;
                                        return kind == Kind::Input || kind == Kind::Register;
                                    },
                                    budget);
    }

    // Whether a bit can be 1 and whether it can be 0.
    struct Levels {
        Bit one, zero;
    };
    using LevelMap = std::unordered_map<Bit, Levels>;

    // Every use of a split bit is unknown on its own. Unlike a single 0/1
    // substitution, this keeps a reconvergent path that can glitch.
    std::optional<Levels> levelsOf(Bit root, LevelMap& known, const std::unordered_set<Bit>& split, size_t& steps) {
        auto get = [&](Bit x) {
            const auto r = known.at(x & ~Bit(1));
            return x & 1 ? Levels{r.zero, r.one} : r;
        };
        std::vector<Bit> stack{root & ~Bit(1)};
        while (!stack.empty()) {
            const Bit x = stack.back();
            if (known.contains(x)) {
                stack.pop_back();
                continue;
            }
            if (!steps)
                return std::nullopt;
            --steps;
            const auto n = g.node(x);
            if (n.kind == Kind::Constant || BitGraph::isLeaf(n)) {
                if (n.kind != Kind::Constant && n.kind != Kind::Input && n.kind != Kind::Register)
                    return std::nullopt;
                known[x] = split.contains(x) ? Levels{True, True} : Levels{x, x ^ 1};
                stack.pop_back();
                continue;
            }
            const auto height = stack.size();
            for (const Bit need : {n.a, n.b, n.c})
                if ((need != n.c || n.kind == Kind::Mux) && !known.contains(need & ~Bit(1)))
                    stack.push_back(need & ~Bit(1));
            if (stack.size() > height)
                continue;
            const auto a = get(n.a), b = get(n.b);
            // Logic without a split bit keeps its value. Taking it apart makes a wide comparison too large.
            const auto same = [&](Bit y) { return get(y).one == y && get(y).zero == (y ^ 1); };
            if (same(n.a) && same(n.b) && (n.kind != Kind::Mux || same(n.c))) {
                known[x] = {x, x ^ 1};
            } else if (n.kind == Kind::And) {
                known[x] = {g.both(a.one, b.one), g.either(a.zero, b.zero)};
            } else {
                // a ^ b selects ~b or b.
                const auto yes = n.kind == Kind::Mux ? b : Levels{b.zero, b.one};
                const auto no = n.kind == Kind::Mux ? get(n.c) : b;
                known[x] = {g.either(g.both(a.one, yes.one), g.both(a.zero, no.one)),
                            g.either(g.both(a.one, yes.zero), g.both(a.zero, no.zero))};
            }
        }
        return get(root);
    }

    bool unaffectedBy(const Word& bits, Bit leaf, size_t& steps) {
        std::unordered_set<Bit> source;
        for (const Bit bit : bits)
            source.insert(bit & ~Bit(1));
        const auto& clock = clocking(leaf);
        if (clock.problem)
            return false;
        const Bit data = ungated(leaf);
        const auto resets = leavesIn(clock.controls);
        Word events{clock.edge, clock.gate};
        LevelMap inactive;
        for (const Bit control : clock.controls) {
            if (BitGraph::isConstant(control))
                continue;
            // A reset or set has its own check. Anything else that the
            // active level loads arrives as if the control were a clock.
            LevelMap active{{control & ~Bit(1), control & 1 ? Levels{False, True} : Levels{True, False}}};
            const auto loaded = levelsOf(data, active, {}, steps);
            if (loaded && visitLeaves({loaded->one}, [&](Bit x) { return resets.contains(x); }, steps))
                inactive[control & ~Bit(1)] = control & 1 ? Levels{True, False} : Levels{False, True};
            else
                events.push_back(control);
        }
        const auto settled = [&](Bit root, LevelMap& known) {
            const auto r = levelsOf(root, known, source, steps);
            return r && g.alwaysTrue(g.both(r->one, r->zero) ^ 1);
        };
        // A reset that gates the clock is a use of its own.
        LevelMap free;
        return std::ranges::all_of(events, [&](Bit event) { return settled(event, free); }) && settled(data, inactive);
    }

    Word readBy(Bit leaf, const Word& bits) {
        const auto& clock = clocking(leaf);
        Word roots = clock.controls, out;
        roots.insert(roots.end(), {clock.edge, clock.gate, ungated(leaf)});
        if (clock.problem || !resolved(roots, MaxNodes))
            return bits;
        const auto leaves = leavesIn(std::move(roots));
        std::ranges::copy_if(bits, std::back_inserter(out), [&](Bit bit) { return leaves.contains(bit & ~Bit(1)); });
        return out;
    }

    std::unordered_set<Bit> leavesIn(Word todo) {
        std::unordered_set<Bit> leaves;
        visitLeaves(std::move(todo), [&](Bit x) {
            leaves.insert(x);
            return true;
        });
        return leaves;
    }

    // Whether `held` is the last value of a latch that now has the value `now`.
    bool isLatch(Bit now, Bit held) {
        if (!BitGraph::isLeaf(g.node(held)))
            return false;
        const auto [symbol, bit, what, reads] = g.leafOf(held);
        const auto hold = holds.find(symbol);
        return hold != holds.end() && hold->second[bit] == (held & ~Bit(1)) &&
               settle(value(*symbol)[bit]) == (now ^ (held & 1));
    }

    // Moves the edge from the output of clock gates to their source. The output of a gate only
    // rises with its source if a latch keeps the enable while the source is high.
    void openGates(Clocking& out) {
        for (bool found = true; std::exchange(found, false);) {
            const auto gate = g.node(out.edge);
            if (out.edge & 1 || gate.kind != Kind::And)
                return;
            for (const auto& [source, latch] : {std::pair(gate.a, gate.b), std::pair(gate.b, gate.a)}) {
                const auto n = g.node(latch);
                Bit high = False, low = False; // the latch while its source is 1 and while it is 0
                if (n.kind == Kind::Mux && n.a >> 1 == source >> 1)
                    std::tie(high, low) = source & 1 ? std::pair(n.c, n.b) : std::pair(n.b, n.c);
                else if (n.kind == Kind::And && (n.a == source || n.b == source)) // of a constant enable
                    high = n.a == source ? n.b : n.a;
                if (!isLatch(latch, high ^ (latch & 1)))
                    continue;
                out.edge = source;
                out.latches.emplace_back(high & ~Bit(1), low ^ (latch & 1));
                out.gate = g.both(out.gate, out.latches.back().second);
                found = true;
                break;
            }
        }
    }

    const Clocking& clocking(Bit leaf) { return clocking(writerOf(leaf).owner->as<ProceduralBlockSymbol>()); }

    const Clocking& clocking(const ProceduralBlockSymbol& block) {
        const auto [it, added] = clockings.try_emplace(&block);
        auto& out = it->second;
        if (!added)
            return out;
        out.block = &block;
        const auto& timed = block.getBody().as<TimedStatement>();
        std::vector<const SignalEventControl*> events;
        if (const auto* one = timed.timing.as_if<SignalEventControl>())
            events.push_back(one);
        else
            for (const auto* event : timed.timing.as<EventListControl>().events)
                events.push_back(event->as_if<SignalEventControl>());
        std::vector<Target> read;
        eachPart(calledBody(timed.stmt), [&](const Target& t) { read.push_back(t); });
        std::vector<const SignalEventControl*> clocks;
        for (const auto* event : events) {
            // The event of a clocking block comes after the updates of its clock edge.
            if (!event || (event->edge != EdgeKind::PosEdge && event->edge != EdgeKind::NegEdge)) {
                out.problem = "an event that is not a clock edge";
                return out;
            }
            // The block tests its asynchronous controls, not its clock. Both can be bits of one variable.
            bool tested = false;
            eachPart(event->expr, [&](const Target& t) {
                tested |= std::ranges::any_of(read, [&](const Target& r) {
                    return r.symbol == t.symbol && (r.range.covers(t.range.lo) || t.range.covers(r.range.lo));
                });
            });
            if (!tested || events.size() == 1)
                clocks.push_back(event);
        }
        if (clocks.size() > 1) { // it can also test one through a signal that is computed from it
            Word values;
            for (const auto& r : read)
                for (size_t i = 0; const Bit bit : value(*r.symbol))
                    if (r.range.covers(i++))
                        values.push_back(settle(bit));
            const auto known = leavesIn(std::move(values));
            std::erase_if(clocks, [&](const auto* event) {
                const auto leaves = leavesIn(settle(eval(event->expr, nullptr)));
                return !leaves.empty() && std::ranges::all_of(leaves, [&](Bit leaf) { return known.contains(leaf); });
            });
        }
        if (clocks.size() != 1) {
            out.problem = clocks.empty() ? "no clock event" : "several clock events";
            return out;
        }
        const auto* clock = clocks[0];
        if (clock->iffCondition)
            out.runs = any(eval(*clock->iffCondition, nullptr));
        for (const auto* event : events) {
            const auto w = eval(event->expr, nullptr);
            if (w.empty() || (event != clock && event->iffCondition)) {
                out.problem = "an unsupported event expression";
                return out;
            }
            const Bit level = settle(w[0]) ^ Bit(event->edge == EdgeKind::NegEdge);
            if (event == clock) {
                out.event_symbol = namedSignal(event->expr);
                out.negative_event = event->edge == EdgeKind::NegEdge;
                out.edge = level;
                openGates(out);
            } else {
                out.controls.push_back(level);
                out.runs = g.either(out.runs, level);
            }
        }
        return out;
    }

    Bit next(Bit leaf) {
        Bit ticks = clocking(leaf).gate;
        for (const Bit control : clocking(leaf).controls)
            ticks = g.either(ticks, control);
        return g.choose(ticks, ungated(leaf), leaf);
    }

    Bit ungated(Bit leaf) {
        const auto [it, added] = nexts.try_emplace(leaf, leaf);
        if (added) {
            const auto [symbol, bit] = std::pair(g.leafOf(leaf).symbol, g.leafOf(leaf).bit);
            const Bit runs = clocking(leaf).runs;
            if (const auto* written = run(writerOf(leaf))->find(*symbol))
                it->second = settle(g.choose(runs, (*written)[bit], leaf));
        }
        return it->second;
    }

    // Replaces the signals that were still being computed when they were read.
    Bit settle(Bit root) {
        auto state = [&](Bit x) -> Bit& {
            if ((x >> 1) >= settled.size())
                settled.resize(g.size(), None);
            return settled[x >> 1];
        };
        auto get = [&](Bit x) { return state(x) ^ (x & 1); };
        std::vector<Bit> stack{root & ~Bit(1)};
        while (!stack.empty()) {
            const Bit x = stack.back();
            if (state(x) < Open) {
                stack.pop_back();
                continue;
            }
            state(x) = Open;
            const auto n = g.node(x);
            const bool pending = n.kind == Kind::Pending;
            Word needs;
            if (pending)
                needs = {value(*g.leafOf(x).symbol)[g.leafOf(x).bit]};
            else if (n.kind != Kind::Constant && !BitGraph::isLeaf(n))
                needs = {n.a, n.b, n.c};
            const auto height = stack.size();
            for (const Bit need : needs) {
                if (state(need) == None)
                    stack.push_back(need & ~Bit(1));
                // Only a signal can lead back to a node above it: a loop.
                if (state(need) == Open) {
                    const Bit signal = pending ? x : need; // or an operator, which has no name
                    const auto leaf = BitGraph::isLeaf(g.node(signal)) ? g.leafOf(signal) : BitGraph::Leaf{};
                    const Bit loop = unknownBit("a combinational loop", leaf.symbol, leaf.bit);
                    state(signal) = loop;
                }
            }
            if (stack.size() > height || state(x) < Open)
                continue;
            Bit out = x;
            if (pending)
                out = get(needs[0]);
            else if (n.kind == Kind::And)
                out = g.both(get(n.a), get(n.b));
            else if (n.kind == Kind::Xor)
                out = g.differ(get(n.a), get(n.b));
            else if (n.kind == Kind::Mux)
                out = g.choose(get(n.a), get(n.b), get(n.c));
            state(x) = out;
            stack.pop_back();
        }
        return get(root);
    }

    Word settle(Word w) {
        for (auto& bit : w)
            bit = settle(bit);
        return w;
    }
};

BitModel::BitModel(Compilation& compilation) : impl_(std::make_unique<Impl>(compilation, graph)) {}

BitModel::BitModel(Compilation& compilation, CaseMatches& matches) : BitModel(compilation) {
    impl_->caseMatches = &matches;
}

BitModel::BitModel(Compilation& compilation, const ScalarLevels& levels) : BitModel(compilation) {
    // Bind a constrained pin before following its driver. Other consumers
    // of the same driver must still observe the unconstrained signal.
    for (const auto& [symbol, high] : levels)
        if (flatWidth(symbol->getType()) == 1)
            impl_->values[&canonicalSignal(*symbol)] = {Impl::Value::Done, {Bit(high)}};
}

void BitModel::bindInputBits(const std::map<std::string, bool>& cases, std::vector<std::string>& names) {
    for (const auto* symbol : impl_->inputs) {
        const auto base = symbol->getHierarchicalPath();
        const auto first = cases.lower_bound(base + "[");
        if (first == cases.end() || !first->first.starts_with(base + "["))
            continue;
        // Preserve the input leaves of every other lane, including ascending ranges.
        auto word = impl_->value(*symbol);
        for (uint32_t i = 0; i < word.size(); ++i) {
            if (graph.node(word[i]).kind != BitGraph::Kind::Input)
                continue;
            const auto path = base + selectOf(*symbol, i);
            if (auto it = cases.find(path); it != cases.end()) {
                word[i] = Bit(it->second);
                names.push_back(path + " to " + (it->second ? "1" : "0"));
            }
        }
        if (!word.empty())
            impl_->values[&canonicalSignal(*symbol)] = {Impl::Value::Done, std::move(word)};
    }
    std::ranges::sort(names);
}

BitModel::~BitModel() = default;

Word BitModel::expression(Compilation& compilation, BitGraph& graph, const Expression& expr, const Bindings& bindings,
                          const Block* block, Word* requiredTrue) {
    Impl model(compilation, graph, &bindings);
    model.requiredTrue = requiredTrue;
    const auto before = graph.size();
    try {
        Word value;
        if (block) {
            Impl::Env env;
            model.limit = graph.size() + 32768;
            for (const auto* target : block->targets) {
                const auto initial = bindings.find(target);
                if (initial == bindings.end())
                    return {};
                env.now.set(target->as<NamedValueExpression>().symbol, initial->second);
            }
            model.exec(block->body, env);
            // The scan also permits automatic loop counters.
            for (const auto& [symbol, bits] : env.now.all()) {
                if (std::ranges::any_of(block->targets, [&](const Expression* result) {
                        return &result->as<NamedValueExpression>().symbol == symbol;
                    }))
                    continue;
                const auto* local = symbol->as_if<VariableSymbol>();
                if (!local || local->lifetime != VariableLifetime::Automatic)
                    return {};
            }
            if (!env.later.all().empty())
                return {};
            for (const auto* target : block->targets) {
                const auto* bits = env.find(&Impl::Env::now, target->as<NamedValueExpression>().symbol);
                if (!bits || bits->size() != target->type->getBitWidth())
                    return {};
                value.insert(value.end(), bits->begin(), bits->end());
            }
        } else {
            value = model.eval(expr, nullptr);
        }
        for (size_t i = before; i < graph.size(); ++i) {
            if (BitGraph::isLeaf(graph.node(Bit(i * 2))))
                return {};
        }
        return value;
    } catch (const Impl::Unsupported&) {
        return {};
    }
}

const BitModel::Clocking& BitModel::clocking(Bit leaf) {
    return impl_->clocking(leaf);
}

const BitModel::Clocking& BitModel::clocking(const ProceduralBlockSymbol& block) {
    return impl_->clocking(block);
}

Bit BitModel::next(Bit leaf) {
    return impl_->next(leaf & ~Bit(1));
}

Bit BitModel::ungated(Bit leaf) {
    return impl_->ungated(leaf & ~Bit(1));
}

std::vector<bool> BitModel::written(const Expression& target) {
    const auto* e = &target;
    while (const auto* conversion = e->as_if<ConversionExpression>())
        e = &conversion->operand();
    return impl_->widen(*e, std::vector<bool>(flatWidth(*e->type), true));
}

std::string BitModel::selectOf(const ValueSymbol& symbol, uint32_t bit) {
    return selectIn(symbol.getType(), bit);
}

const Word* BitModel::reads(Bit leaf) {
    const auto* raw = graph.leafOf(leaf).reads.get();
    if (!raw)
        return nullptr;
    const auto [it, added] = impl_->settled_reads.try_emplace(raw);
    if (added)
        it->second = impl_->settle(*raw);
    return &it->second;
}

std::optional<Word> BitModel::sources(const Word& leaves) {
    return impl_->sources(leaves);
}

std::optional<Word> BitModel::latchSources(Bit leaf) {
    const auto& l = graph.leafOf(leaf);
    const auto it = impl_->holds.find(l.symbol);
    if (it == impl_->holds.end() || it->second[l.bit] != leaf)
        return std::nullopt;
    return impl_->sources({leaf});
}

bool BitModel::startsLate(Bit leaf) {
    return impl_->late.contains(graph.leafOf(leaf).symbol);
}

bool BitModel::freeAtPowerUp(Bit leaf) const {
    const auto& bit = graph.leafOf(leaf);
    if (!bit.symbol->getType().isFourState() || Impl::initializerOf(*bit.symbol))
        return false;
    const auto it = impl_->drivers.find(bit.symbol);
    return it == impl_->drivers.end() || std::ranges::none_of(it->second, [&](const auto& driver) {
               return driver.kind == Impl::Driver::Initial && driver.covers(bit.bit);
           });
}

std::optional<bool> BitModel::initial(Bit leaf) {
    if (startsLate(leaf))
        return std::nullopt;
    const Bit start = impl_->startOf(*graph.leafOf(leaf).symbol)[graph.leafOf(leaf).bit];
    return start == None ? std::nullopt : std::optional(start == BitGraph::True);
}

Word BitModel::value(const Expression& expr) {
    try {
        return impl_->settle(impl_->eval(expr, nullptr));
    } catch (const Impl::Unsupported&) {
        return {};
    }
}

bool BitModel::resolved(const ValueSymbol& symbol, size_t budget) {
    return impl_->resolved(value(symbol), budget);
}

bool BitModel::unaffectedBy(const Word& bits, Bit leaf, size_t& steps) {
    return impl_->unaffectedBy(bits, leaf, steps);
}

Word BitModel::readBy(Bit leaf, const Word& bits) {
    return impl_->readBy(leaf, bits);
}

Word BitModel::value(const ValueSymbol& symbol) {
    return impl_->settle(impl_->value(symbol));
}

} // namespace sv_cdccheck
