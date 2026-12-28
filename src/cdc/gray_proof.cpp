#include "gray_proof.h"

#include "bdd.h"

#include <algorithm>
#include <array>
#include <bit>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <span>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace sv_cdccheck {
namespace {

using Kind = BitGraph::Kind;
using Fns = std::vector<Fn>;

constexpr size_t MaxNodes = size_t(1) << 16; // of a decision diagram

// The nodes that some values are computed from, operands first. Does not go beyond the nodes `within`, if that is given.
std::vector<uint32_t> coneOf(const BitGraph& g, const Word& roots, Effort& effort,
                             const std::unordered_set<uint32_t>* within = nullptr) {
    std::vector<uint32_t> cone, todo;
    std::unordered_set<uint32_t> seen;
    for (const Bit x : roots)
        todo.push_back(x >> 1);
    while (!todo.empty()) {
        const auto n = todo.back();
        todo.pop_back();
        if ((within && !within->contains(n)) || !seen.insert(n).second)
            continue;
        effort.spend(1);
        cone.push_back(n);
        const auto& node = g.node(n << 1);
        if (node.kind != Kind::Constant && !BitGraph::isLeaf(node))
            for (const Bit x : {node.a, node.b, node.c})
                todo.push_back(x >> 1);
    }
    std::ranges::sort(cone);
    return cone;
}

// The nodes behind some values that depend on the registers `from`.
std::unordered_set<uint32_t> behindOf(const BitGraph& g, const Word& roots, const std::unordered_set<Bit>& from,
                                      Effort& effort) {
    std::unordered_set<uint32_t> behind;
    for (const auto n : coneOf(g, roots, effort)) {
        const auto& node = g.node(n << 1);
        if (BitGraph::isLeaf(node)
                ? from.contains(n << 1)
                : behind.contains(node.a >> 1) || behind.contains(node.b >> 1) || behind.contains(node.c >> 1))
            behind.insert(n);
    }
    return behind;
}

// The registers, inputs and unknown signals that some values are computed from.
Word leavesOf(const BitGraph& g, const Word& roots, Effort& effort) {
    Word out;
    for (const auto n : coneOf(g, roots, effort))
        if (BitGraph::isLeaf(g.node(n << 1)))
            out.push_back(n << 1);
    return out;
}

// Logic as functions of the bits of some registers. The rest of a large design can decide when a counter goes on, so
// signals that these bits do not reach, and what enables all the `roots` alike, are variables: they can have any
// value. That forgets how two of them depend on each other, unless the functions are `whole`.
class Functions {
public:
    struct Scope {
        Word roots;               // what to compute
        std::vector<Word> states; // the registers
        size_t alike = 0;         // how many of the first roots have an enable in common
        Word kept;                // signals that logic is followed from, too
        bool whole = false;
    };

    // `level` 0 is free for the caller. The variables of the bits with the same position in their word are next to each
    // other, and so are those of the signals that these bits are compared with.
    Functions(const BitGraph& g, const Scope& scope, Effort& effort)
        : bdd(effort, MaxNodes), bits(scope.states.size()), g_(g), cone_(coneOf(g, scope.roots, effort)) {
        std::set<std::tuple<uint32_t, bool, uint32_t>> order; // the place, whether a signal, which one
        for (uint32_t word = 0; word < scope.states.size(); ++word)
            for (uint32_t i = 0; i < scope.states[word].size(); ++i) {
                parts_[scope.states[word][i] >> 1] = {.place = i, .varies = true, .computed = true};
                order.insert({i, false, word});
            }
        uint64_t all = 0;
        for (size_t i = 0; i < scope.alike; ++i) {
            const uint64_t root = uint64_t(1) << i % 64;
            parts_[scope.roots[i] >> 1].roots |= root;
            all |= root;
        }
        for (auto n = cone_.rbegin(); n != cone_.rend(); ++n)
            if (const auto& node = g_.node(*n << 1); node.kind != Kind::Constant && !BitGraph::isLeaf(node))
                for (const Bit x : {node.a, node.b, node.c})
                    parts_[x >> 1].roots |= parts_[*n].roots;
        const std::unordered_set<Bit> kept(scope.kept.begin(), scope.kept.end());
        auto use = [&](Bit x) {
            if (const auto& part = parts_.at(x >> 1); !part.computed && !BitGraph::isConstant(x))
                order.insert({part.place, true, x >> 1});
        };
        for (const auto n : cone_) {
            const auto& node = g_.node(n << 1);
            auto& part = parts_[n];
            if (node.kind == Kind::Constant || part.computed)
                continue;
            if (BitGraph::isLeaf(node)) {
                part.place = g_.leafOf(n << 1).bit;
                part.open = !kept.contains(n << 1);
                continue;
            }
            bool closed = false; // whether an operand is computed from the state and what is kept alone
            for (const Bit x : {node.a, node.b, node.c}) {
                const auto& from = parts_.at(x >> 1);
                part.place = std::min(part.place, from.place);
                part.varies |= from.varies;
                part.open |= from.open;
                closed |= !from.open && !BitGraph::isConstant(x);
            }
            const bool alike = all && part.roots == all;
            part.computed = scope.whole || !part.open || closed || (part.varies && !alike);
            if (part.computed)
                for (const Bit x : {node.a, node.b, node.c})
                    use(x);
        }
        for (const Bit x : scope.roots)
            use(x);
        for (const auto& [place, free, index] : order) {
            const Fn variable = bdd.variable(++levels_);
            if (free) {
                parts_.at(index).value = variable;
                signals_.emplace(levels_, index << 1);
            } else {
                bits[index].push_back(variable);
            }
        }
    }

    void set(const Word& state, const Fns& values) {
        for (size_t i = 0; i < state.size(); ++i)
            parts_.at(state[i] >> 1).value = values[i];
    }

    // Computes the nodes from the values of the state.
    void run() {
        for (const auto n : cone_) {
            const auto& node = g_.node(n << 1);
            auto& part = parts_.at(n);
            if (!part.computed || BitGraph::isLeaf(node))
                continue;
            const Fn a = of(node.a), b = of(node.b);
            part.value = node.kind == Kind::And   ? bdd.both(a, b)
                         : node.kind == Kind::Xor ? bdd.differ(a, b)
                                                  : bdd.ite(a, b, of(node.c));
        }
    }

    Fn of(Bit x) const { return BitGraph::isConstant(x) ? Fn(x) : parts_.at(x >> 1).value ^ (x & 1); }

    Fns of(const Word& word) const {
        Fns out;
        for (const Bit x : word)
            out.push_back(of(x));
        return out;
    }

    // The signals that are variables of a function, by level.
    std::map<uint32_t, Bit> signalsOf(Fn f) const {
        std::map<uint32_t, Bit> out;
        for (const auto level : bdd.support(f))
            if (const auto it = signals_.find(level); it != signals_.end())
                out.insert(*it);
        return out;
    }

    Bdd bdd;
    std::vector<Fns> bits; // variables for the values of each state word

private:
    struct Part {
        uint64_t roots = 0;    // a bit for each root that it is part of, or for every 64th
        uint32_t place = ~0u;  // the lowest position of a bit that it depends on
        bool varies = false;   // with the state
        bool open = false;     // it depends on a signal that is neither state nor kept
        bool computed = false; // from its operands, or set
        Fn value = None;
    };
    const BitGraph& g_;
    std::vector<uint32_t> cone_;
    std::unordered_map<uint32_t, Part> parts_;
    std::unordered_map<uint32_t, Bit> signals_; // by level
    uint32_t levels_ = 0;
};

Word nextOf(BitModel& model, const Word& word) {
    Word out;
    for (const Bit x : word)
        out.push_back(model.next(x));
    return out;
}

Fns grayOf(Bdd& bdd, Fns word) {
    for (size_t i = 0; i + 1 < word.size(); ++i)
        word[i] = bdd.differ(word[i], word[i + 1]);
    return word;
}

// Adds a bit to a word, or takes it away.
Fns step(Bdd& bdd, Fns word, Fn carry, bool up) {
    for (Fn& bit : word) {
        const Fn next = bdd.both(up ? bit : bit ^ 1, carry);
        bit = bdd.differ(bit, carry);
        carry = next;
    }
    return word;
}

Fn equal(Bdd& bdd, const Fns& a, const Fns& b) {
    Fn out = True;
    for (size_t i = 0; i < a.size(); ++i)
        out = bdd.both(out, bdd.differ(a[i], b[i]) ^ 1);
    return out;
}

// How a code relates to the register that counts.
enum class Count {
    Itself,  // the code says how far it is
    Current, // it holds the code of the count
    Earlier, // or of the count before the last edge
};

// What signals hold once the resets have been active for a while, as functions of those inputs that can be a reset at
// either level. Logic and registers behind resets alone have such a value, like the last one of a reset synchronizer.
// One that reads itself could go on by itself.
class InReset {
public:
    struct Value {
        Fn level = None;    // None if anything else than resets decides about it
        bool reset = false; // whether one does, and not constants alone
    };

    InReset(BitModel& model, const ResetPins& is_reset, Effort& effort)
        : model_(model), is_reset_(is_reset), effort_(effort), bdd_(effort, ~size_t(0)) {}

    Value of(Bit x, int depth = 0) {
        const auto [it, added] = known_.try_emplace(x >> 1); // also for a register that reads itself
        Value& value = it->second;
        if (added)
            value = find(x & ~Bit(1), depth + 1);
        return {value.level == None ? None : value.level ^ (x & 1), value.reset};
    }

private:
    Value find(Bit x, int depth) {
        effort_.spend(1);
        const auto node = model_.graph.node(x);
        if (node.kind == Kind::Constant)
            return {False};
        // shortcut: at most 4096 gates and registers in a row, more once a reset takes that long
        if (depth > 4096)
            return {};
        if (node.kind == Kind::Input) {
            const auto& l = model_.graph.leafOf(x);
            const bool low = is_reset_(*l.symbol, l.bit, false), high = is_reset_(*l.symbol, l.bit, true);
            return low && high ? Value{bdd_.variable(++variables_), true}
                   : low       ? Value{False, true}
                   : high      ? Value{True, true}
                               : Value{};
        }
        if (node.kind == Kind::Register)
            return model_.startsLate(x) || model_.clocking(x).problem ? Value{} : of(model_.next(x), depth);
        if (BitGraph::isLeaf(node))
            return {};
        const Value a = of(node.a, depth), b = of(node.b, depth), c = of(node.c, depth);
        if (a.level == None || b.level == None || c.level == None)
            return {};
        return {node.kind == Kind::And   ? bdd_.both(a.level, b.level)
                : node.kind == Kind::Xor ? bdd_.differ(a.level, b.level)
                                         : bdd_.ite(a.level, b.level, c.level),
                a.reset || b.reset || c.reset};
    }

    BitModel& model_;
    const ResetPins& is_reset_;
    Effort& effort_;
    Bdd bdd_; // without a limit of its own, so that nothing is asked again after one was exceeded
    uint32_t variables_ = 0;
    std::unordered_map<uint32_t, Value> known_; // by node
};

// Whether one of the registers `own` decides about some signals, directly or through up to `stages` other registers.
// Empty when this is not known.
std::optional<bool> isDecidedBy(BitModel& model, const std::unordered_set<Bit>& own, Word signals, int stages,
                                Effort& effort) {
    const auto& g = model.graph;
    std::unordered_set<Bit> seen;
    for (int stage = 0; stage <= stages; ++stage) {
        Word behind;
        while (!signals.empty()) {
            Word unmodelled;
            for (const Bit x : leavesOf(g, signals, effort)) {
                if (own.contains(x))
                    return true;
                if (g.node(x).kind == Kind::Input || !seen.insert(x).second)
                    continue;
                if (g.node(x).kind != Kind::Register || model.startsLate(x) || model.clocking(x).problem)
                    unmodelled.push_back(x);
                else if (stage < stages)
                    behind.insert(behind.end(), {model.next(x), model.clocking(x).edge});
            }
            auto sources = model.sources(unmodelled);
            if (!sources)
                return std::nullopt;
            signals = std::move(*sources);
        }
        signals = std::move(behind);
    }
    return false;
}

// Whether random values show that `code` does not go through a Gray code, which takes little time where a proof can take
// long. `count` is the register that counts, or empty. In a reset, the registers load the same whatever they held.
bool isRefuted(BitModel& model, const Word& code, const Word& count, Effort& effort) {
    using Values = std::vector<uint64_t>; // 64 cases at once
    const auto& g = model.graph;
    const Word next = nextOf(model, code);
    const auto cone = coneOf(g, next, effort);
    std::unordered_map<uint32_t, uint64_t> values;
    std::mt19937_64 random; // the same in every run
    for (const auto n : cone)
        values[n] = g.node(n << 1).kind == Kind::Constant ? 0 : random();
    auto valueOf = [&](Bit x) { return values.at(x >> 1) ^ (0 - uint64_t(x & 1)); };
    auto set = [&](const Word& word, const Values& to) {
        for (size_t i = 0; i < word.size(); ++i)
            values[word[i] >> 1] = to[i] ^ (0 - uint64_t(word[i] & 1));
    };
    std::array<Values, 2> after;
    uint64_t jumps = 0;
    for (Values& loaded : after) {
        Values held(code.size()), from(code.size()), to(code.size());
        std::ranges::generate(held, std::ref(random));
        uint64_t carry = ~uint64_t(0);
        for (size_t i = 0; i < code.size(); ++i) {
            to[i] = held[i] ^ carry;
            carry &= held[i];
            from[i] = held[i];
        }
        for (size_t i = 0; i + 1 < code.size(); ++i) {
            from[i] ^= from[i + 1];
            to[i] ^= to[i + 1];
        }
        set(count, held);
        set(code, from);
        for (const auto n : cone) {
            const auto& node = g.node(n << 1);
            if (node.kind == Kind::Constant || BitGraph::isLeaf(node))
                continue;
            const auto a = valueOf(node.a), b = valueOf(node.b);
            values[n] = node.kind == Kind::And   ? a & b
                        : node.kind == Kind::Xor ? a ^ b
                                                 : (a & b) | (~a & valueOf(node.c));
        }
        uint64_t stays = ~uint64_t(0), advances = stays;
        for (size_t i = 0; i < code.size(); ++i) {
            loaded.push_back(valueOf(next[i]));
            stays &= ~(loaded[i] ^ from[i]);
            advances &= ~(loaded[i] ^ to[i]);
        }
        jumps |= ~(stays | advances);
    }
    uint64_t depends = 0;
    for (size_t i = 0; i < code.size(); ++i)
        depends |= after[0][i] ^ after[1][i];
    return depends & jumps;
}

// A table can put the reflected Gray bits in any order. Match its outputs as functions of the counter
// outside reset, then prove the reordered register with the same reset and transition checks as usual.
Word grayOrder(BitModel& model, const Word& code, const Word& count, const Word& reads, Effort& effort) {
    const Word controls = model.clocking(code[0]).controls;
    std::unordered_set<Bit> inputs(count.begin(), count.end());
    for (const Bit control : controls)
        inputs.insert(control & ~Bit(1));
    if (!std::ranges::all_of(reads, [&](Bit x) { return inputs.contains(x); }))
        return {};
    const Word next = nextOf(model, code);
    Functions::Scope scope{.roots = next, .states = {count}, .whole = true};
    scope.roots.insert(scope.roots.end(), controls.begin(), controls.end());
    Functions logic(model.graph, scope, effort);
    logic.set(count, logic.bits[0]);
    logic.run();
    Bdd& bdd = logic.bdd;
    Fn running = True;
    for (const Fn active : logic.of(controls))
        running = bdd.both(running, active ^ 1);
    std::unordered_map<Fn, Bit> outputs;
    for (size_t i = 0; i < code.size(); ++i)
        if (!outputs.emplace(bdd.both(running, logic.of(next[i])), code[i]).second)
            return {};
    Word ordered;
    for (const Fn bit : grayOf(bdd, logic.bits[0])) {
        const auto it = outputs.find(bdd.both(running, bit));
        if (it == outputs.end())
            return {};
        ordered.push_back(it->second);
        outputs.erase(it);
    }
    return ordered;
}

// Whether `code` always holds the Gray code of `count`, in the way that `relation` says, and that goes up by at most
// one at each edge, except in a reset.
bool isGrayCodeOf(BitModel& model, const Word& code, const Word& count, Count relation, bool whole, InReset& in_reset,
                  Effort& effort) {
    const auto& g = model.graph;
    const Word next_code = nextOf(model, code), next_count = nextOf(model, count);
    const Word controls = model.clocking(code[0]).controls;
    Functions::Scope scope{.roots = next_code, .states = {code, count}, .whole = whole};
    scope.roots.insert(scope.roots.end(), next_count.begin(), next_count.end());
    scope.alike = scope.roots.size();
    std::vector<std::pair<Bit, Fn>> resets; // with their levels
    for (const Bit x : leavesOf(g, scope.roots, effort))
        if (const auto value = in_reset.of(x); value.reset)
            resets.emplace_back(x, value.level);
    scope.roots.insert(scope.roots.end(), controls.begin(), controls.end());
    scope.kept = leavesOf(g, controls, effort);
    for (const auto& [x, level] : resets)
        scope.kept.push_back(x);
    Functions logic(g, scope, effort);
    Bdd& bdd = logic.bdd;

    // A reset loads constants, whatever the registers held.
    logic.set(code, logic.bits[0]);
    logic.set(count, logic.bits[1]);
    logic.run();
    Fn reset = False;
    auto isReset = [&](Fn active) {
        const Fn alone = bdd.both(active, reset ^ 1);
        for (const Word* word : {&next_code, &next_count})
            for (const Fn loaded : logic.of(*word))
                if (bdd.both(alone, loaded) != False && bdd.both(alone, loaded ^ 1) != False)
                    return false;
        reset = bdd.either(reset, active);
        return true;
    };
    if (!std::ranges::all_of(logic.of(controls), isReset))
        return false;
    // One behind a register that never holds its level is of no use at the start.
    bool starts = std::ranges::any_of(controls, [&](Bit x) { return in_reset.of(x).level != False; });
    for (const auto& [x, level] : resets)
        for (const Fn never : {True, False}) // low or high, unless it never is
            if (level != never && isReset(logic.of(x) ^ never))
                starts = true;

    auto isRelated = [&](const Fns& a, const Fns& b) {
        if (relation == Count::Itself)
            return true;
        Fn holds = equal(bdd, a, grayOf(bdd, b));
        if (relation == Count::Earlier)
            holds = bdd.either(holds, equal(bdd, a, grayOf(bdd, step(bdd, b, True, false))));
        return holds == True;
    };
    if (!starts) {
        std::array<Fns, 2> first;
        for (size_t i = 0; i < 2; ++i)
            for (const Bit x : i ? count : code) {
                const auto value = model.initial(x);
                if (!value)
                    return false;
                first[i].push_back(*value ? True : False);
            }
        if (!isRelated(first[0], first[1]))
            return false;
    }

    const Fns held = step(bdd, logic.bits[0], relation == Count::Earlier ? bdd.variable(0) : False, false);
    logic.set(code, grayOf(bdd, held));
    logic.set(count, logic.bits[0]);
    logic.run();
    const Fns after = logic.of(next_code);
    const Fn stays = equal(bdd, after, grayOf(bdd, held));
    const Fn advances = equal(bdd, after, grayOf(bdd, step(bdd, held, True, true)));
    return bdd.either(reset, bdd.either(stays, advances)) == True && isRelated(after, logic.of(next_count));
}

// Where a signal comes from, through any number of registers. The later of two that it has.
enum class Origin : uint8_t {
    Own,       // neither of the others
    Unknown,   // logic that is not modelled, or not followed within the steps
    OtherSide, // the pointer of the other side
};

// The origins of `signals` other than Own. The registers of the own pointer are not followed: what copies them alone
// says nothing about the other side.
std::unordered_map<Bit, Origin> originsOf(BitModel& model, const std::set<Bit>& signals, const Word& pointer,
                                          const Word& other_side, Effort& effort) {
    const auto& g = model.graph;
    std::unordered_map<Bit, Word> readers; // of each signal
    std::unordered_set<Bit> seen(pointer.begin(), pointer.end());
    seen.insert(other_side.begin(), other_side.end());
    Word todo, unknown;
    auto follow = [&](Bit x) {
        if (seen.insert(x).second)
            todo.push_back(x);
    };
    std::ranges::for_each(signals, follow);
    size_t at = 0;
    try {
        for (; at < todo.size(); ++at) {
            const Bit x = todo[at];
            const auto kind = g.node(x).kind;
            if (kind == Kind::Input)
                continue;
            const bool clocked = kind == Kind::Register;
            const Word* reads = clocked ? nullptr : model.reads(x);
            if (clocked ? model.clocking(x).problem != nullptr : !reads) {
                unknown.push_back(x);
                continue;
            }
            for (const Bit from : leavesOf(g, clocked ? Word{model.next(x)} : *reads, effort)) {
                readers[from].push_back(x);
                follow(from);
            }
        }
    } catch (const GiveUp&) {
        unknown.insert(unknown.end(), todo.begin() + std::ptrdiff_t(at), todo.end());
    }
    std::unordered_map<Bit, Origin> out;
    auto spread = [&](Word reached, Origin origin) {
        while (!reached.empty()) {
            const Bit x = reached.back();
            reached.pop_back();
            if (std::exchange(out[x], origin) != origin)
                if (const auto it = readers.find(x); it != readers.end())
                    reached.insert(reached.end(), it->second.begin(), it->second.end());
        }
    };
    spread(unknown, Origin::Unknown);
    spread(other_side, Origin::OtherSide);
    return out;
}

struct Change {
    Bit when;
    Bit bit; // one that changes then
};

// When the bits of a memory change, as their gates show it. Most bits of a word do so together, and a question about
// each of them takes too long.
std::vector<Change> changesOf(BitModel& model, const Word& memory, Effort& effort) {
    auto& g = model.graph;
    struct Part {
        Bit from;    // the bit of the memory that a node reads, or its inverse, or Several
        Bit written; // when it does not depend on that bit
    };
    constexpr Bit Several = ~Bit(0); // or one in two ways, or one that is toggled
    std::unordered_map<uint32_t, Part> parts;
    auto partOf = [&](Bit x) -> std::optional<Part> {
        const auto it = parts.find(x >> 1);
        if (it == parts.end())
            return std::nullopt;
        const auto& [from, written] = it->second;
        return Part{from == Several ? from : from ^ (x & 1), written};
    };
    for (const Bit x : memory)
        parts[x >> 1] = {x, BitGraph::False};
    const Word next = nextOf(model, memory);
    for (const auto n : coneOf(g, next, effort)) {
        const auto node = g.node(n << 1); // a copy, as the graph grows here
        if (node.kind == Kind::Constant || BitGraph::isLeaf(node))
            continue;
        const auto a = partOf(node.a), b = partOf(node.b), c = partOf(node.c);
        if (!a && !b && !c)
            continue;
        Part part{Several, BitGraph::False};
        if (node.kind == Kind::Mux) {
            if (!a && (!b || !c || b->from == c->from))
                part = {(b ? b : c)->from,
                        g.choose(node.a, b ? b->written : BitGraph::True, c ? c->written : BitGraph::True)};
        } else if (node.kind == Kind::And && (!a || !b)) {
            const auto& [from, written] = a ? *a : *b;
            part = {from, g.either(BitGraph::invert(a ? node.b : node.a), written)};
        }
        parts[n] = part;
    }
    std::vector<Change> out;
    std::unordered_set<Bit> seen;
    for (size_t i = 0; i < memory.size(); ++i) {
        const Part part = partOf(next[i]).value_or(Part{memory[i], BitGraph::True});
        const Bit when = part.from == memory[i] ? part.written : g.differ(next[i], memory[i]);
        if (seen.insert(when).second)
            out.push_back({when, memory[i]});
    }
    return out;
}

// Whether the pointer can stand still until signals of the other side change, while one of `changes` happens to the
// memory. Empty if only what the writes read, beside the pointer or like it, can hold them back.
std::optional<bool> isWrittenWhileWaiting(BitModel& model, const Word& pointer, const std::unordered_set<Bit>& memory,
                                          std::span<const Change> changes, const Word& other_side, bool whole,
                                          Effort& effort) {
    const auto& g = model.graph;
    const Word next_pointer = nextOf(model, pointer), read = leavesOf(g, next_pointer, effort);
    Word changing;
    for (const auto& change : changes)
        changing.push_back(change.when);
    Functions::Scope scope{.roots = next_pointer, .states = {{}}, .whole = whole};
    scope.roots.insert(scope.roots.end(), changing.begin(), changing.end());
    for (const Bit x : leavesOf(g, changing, effort)) // the pointer can wait for a bit of the memory that it reads
        if (memory.contains(x) && !std::ranges::binary_search(read, x))
            scope.states[0].push_back(x);
    for (const Bit x : pointer) { // each register is a word, for the order of the variables
        if (scope.states.size() == 1 || g.leafOf(x).symbol != g.leafOf(scope.states.back()[0]).symbol)
            scope.states.emplace_back();
        scope.states.back().push_back(x);
    }
    Functions logic(g, scope, effort);
    Bdd& bdd = logic.bdd;
    for (size_t i = 0; i < scope.states.size(); ++i)
        logic.set(scope.states[i], logic.bits[i]);
    logic.run();
    const Fns before = logic.of(pointer), after = logic.of(next_pointer);

    // The pointer waits, or goes on. In a reset or a load, where its own value makes no difference, it does neither.
    auto levelsOf = [&](const Fns& variables) {
        std::vector<bool> out;
        for (const Fn variable : variables) {
            out.resize(std::max<size_t>(out.size(), bdd.level(variable) + 1));
            out[bdd.level(variable)] = true;
        }
        return out;
    };
    const auto own = levelsOf(before);
    Fn counts = False;
    for (const Fn bit : after)
        counts = bdd.either(counts, bdd.differ(bdd.exists(bit, own), bdd.forall(bit, own)));
    if (counts == False) // no model of the pointer
        return std::nullopt;
    const Fn stays = equal(bdd, after, before);
    const Fn waits = bdd.both(counts, stays), goes_on = bdd.both(counts, stays ^ 1);

    using Variables = std::map<uint32_t, Bit>; // signals by level
    Variables pointer_reads;
    for (const Fn bit : after)
        pointer_reads.merge(logic.signalsOf(bit));
    // The writes by what they read. A bit is written if that changes one of its values.
    std::map<Variables, Fns> writes;
    for (const auto& [when, bit] : changes) {
        Fn written = logic.of(when);
        if (std::ranges::binary_search(scope.states[0], bit))
            written = bdd.exists(written, levelsOf({logic.of(bit)}));
        auto& alike = writes[logic.signalsOf(written)];
        if (alike.empty() || alike.back() != written)
            alike.push_back(written);
    }

    std::map<uint32_t, Word> leaves; // that a variable is computed from
    std::set<Bit> all;
    auto follow = [&](const Variables& variables) {
        for (const auto& [level, node] : variables)
            if (const auto [it, added] = leaves.try_emplace(level); added) {
                it->second = leavesOf(g, {node}, effort);
                all.insert(it->second.begin(), it->second.end());
            }
    };
    follow(pointer_reads);
    for (const auto& [reads, conditions] : writes)
        follow(reads);
    auto origins = originsOf(model, all, pointer, other_side, effort);

    using Signal = std::pair<const slang::ast::ValueSymbol*, Bit>;
    auto signalOf = [&](Bit x) {
        const auto* symbol = g.leafOf(x).symbol;
        return Signal{symbol, symbol ? 0 : x};
    };
    auto signalsOf = [&](const Variables& variables) {
        std::set<Signal> out;
        for (const auto& [level, node] : variables)
            for (const Bit x : leaves[level])
                out.insert(signalOf(x));
        return out;
    };
    const auto by_pointer = signalsOf(pointer_reads);
    // What the pointer reads from there, or from a later origin, and the write does not.
    auto readFrom = [&](Origin origin, const std::set<Signal>& by_write) {
        std::vector<bool> out;
        for (const auto& [level, node] : pointer_reads) {
            out.resize(level + 1);
            out[level] = std::ranges::any_of(
                leaves[level], [&](Bit x) { return origins[x] >= origin && !by_write.contains(signalOf(x)); });
        }
        return out;
    };
    // Whether a change of these signals alone lets the pointer go on, while `when` holds.
    auto waitsFor = [&](const std::vector<bool>& signals, Fn when) {
        return bdd.both(when, bdd.both(bdd.exists(waits, signals), bdd.exists(goes_on, signals))) != False;
    };
    const auto origin = waitsFor(readFrom(Origin::OtherSide, {}), True) ? Origin::OtherSide : Origin::Unknown;
    Fn any = False;
    for (const auto& [reads, conditions] : writes) {
        // Signals that the write alone reads can hold it back, too, and so can other bits of the memory.
        auto guards = levelsOf(logic.bits[0]);
        for (const auto& [level, node] : reads) {
            guards.resize(std::max<size_t>(guards.size(), level + 1));
            guards[level] = std::ranges::all_of(
                leaves[level], [&](Bit x) { return origins[x] != Origin::Own && !by_pointer.contains(signalOf(x)); });
        }
        Fn free = False; // the writes that they do not
        for (const Fn written : conditions) {
            free = bdd.either(free, bdd.forall(written, guards));
            any = bdd.either(any, written);
        }
        if (waitsFor(readFrom(origin, signalsOf(reads)), free))
            return true;
    }
    for (const auto from : {origin, Origin::Unknown}) // the second includes the first, but can be too much
        if (bdd.both(any, bdd.both(waits, bdd.exists(goes_on, readFrom(from, {})))) != False)
            return std::nullopt;
    return false;
}

} // namespace

std::optional<Word> BitGraph::support(Bit bit) const {
    try {
        Effort effort{4096, false};
        Functions logic(*this, {.roots = {bit}, .whole = true}, effort);
        logic.run();
        Word leaves;
        for (const auto& [level, leaf] : logic.signalsOf(logic.of(bit)))
            leaves.push_back(leaf);
        return leaves;
    } catch (const GiveUp&) {
        return std::nullopt;
    }
}

void BitGraph::mergeEquivalent(Word& roots) const {
    if (roots.size() < 2)
        return;
    try {
        // Only functions in the same decision diagram share an identity.
        Effort effort{16384, false};
        Functions logic(*this, {.roots = roots, .whole = true}, effort);
        logic.run();
        std::unordered_map<Fn, Bit> first;
        for (auto& bit : roots) {
            const Fn f = logic.of(bit);
            if (f > 1) {
                const auto [it, added] = first.try_emplace(f >> 1, bit ^ (f & 1));
                bit = it->second ^ (f & 1);
            }
        }
    } catch (const GiveUp&) {
        // The original graph identities remain valid.
    }
}

bool BitGraph::alwaysTrue(Bit bit) const {
    if (isConstant(bit) || isLeaf(node(bit)))
        return bit == True;
    try {
        Effort effort{1024, false};
        Functions logic(*this, {.roots = {bit}, .whole = true}, effort);
        logic.run();
        return logic.of(bit) == True;
    } catch (const GiveUp&) {
        return false;
    }
}

Word countOf(BitModel& model, const Word& code, const ResetPins& is_reset, Effort& effort) {
    const auto& g = model.graph;
    // Whether a bit is a register that the clock and the asynchronous controls of the code load.
    auto isAlongside = [&](Bit x) {
        if (g.node(x).kind != Kind::Register || model.startsLate(x) || model.clocking(x).problem)
            return false;
        const auto &own = model.clocking(x), &other = model.clocking(code[0]);
        return own.edge == other.edge && own.controls == other.controls;
    };
    if (code.size() < 2 || !std::ranges::all_of(code, isAlongside))
        return {};
    InReset in_reset(model, is_reset, effort);
    auto isProven = [&](const Word& count, Count relation, bool whole) {
        try {
            return isGrayCodeOf(model, code, count, relation, whole, in_reset, effort);
        } catch (const GiveUp&) {
            return false;
        }
    };
    std::vector<Word> counters;
    std::unordered_set<const slang::ast::ValueSymbol*> seen;
    try {
        const Word reads = leavesOf(g, nextOf(model, code), effort);
        for (const Bit x : reads) {
            const auto* symbol = g.leafOf(x).symbol;
            if (g.node(x).kind != Kind::Register || std::ranges::find(code, x) != code.end() ||
                !seen.insert(symbol).second)
                continue;
            Word count = model.value(*symbol);
            if (count.size() == code.size() && std::ranges::all_of(count, isAlongside))
                counters.push_back(std::move(count));
        }
        std::unordered_set<Bit> own(code.begin(), code.end());
        for (const Word& count : counters)
            own.insert(count.begin(), count.end());
        // shortcut: looks behind 4 registers, as in a large design everything decides about a reset at some distance
        if (isDecidedBy(model, own, model.clocking(code[0]).controls, 4, effort).value_or(true))
            return {}; // a pointer that clears itself jumps
        std::vector<const Word*> plausible;
        for (const Word& count : counters)
            if (!isRefuted(model, code, count, effort))
                plausible.push_back(&count);
        const bool alone = !isRefuted(model, code, {}, effort);
        for (const bool whole : {false, true}) {
            for (const Word* count : plausible)
                if (isProven(*count, Count::Current, whole) || isProven(*count, Count::Earlier, whole))
                    return *count;
            if (alone && isProven({}, Count::Itself, whole)) // last, as it takes long when there is a counter
                return code;
        }
        // Limit the fallback to encoders driven only by a single counter and asynchronous controls.
        if (counters.size() == 1) {
            const Word& count = counters.front();
            const Word ordered = grayOrder(model, code, count, reads, effort);
            if (!ordered.empty() && ordered != code &&
                isGrayCodeOf(model, ordered, count, Count::Earlier, true, in_reset, effort))
                return count;
        }
    } catch (const GiveUp&) {}
    return {};
}

// Prove the actual cycle of a small registered encoder. The index can pause
// or advance, and the last legal slot need not be the largest binary value.
// All other inputs are free. A proof here says nothing about FIFO addressing.
size_t grayRingSlots(BitModel& model, const Word& code, const ResetPins& is_reset, Effort& effort) {
    const auto& g = model.graph;
    if (code.size() < 2 || code.size() > 8 || g.node(code.front()).kind != Kind::Register)
        return 0;
    const auto clock = model.clocking(code.front());
    if (clock.controls.size() != 1)
        return 0;
    const Bit reset = clock.controls.front();
    if (g.node(reset).kind != Kind::Input || InReset(model, is_reset, effort).of(reset).level != True)
        return 0;
    auto aligned = [&](Bit x) {
        if (g.node(x).kind != Kind::Register || model.startsLate(x))
            return false;
        const auto& other = model.clocking(x);
        return !other.problem && other.edge == clock.edge && other.controls == clock.controls;
    };
    if (!std::ranges::all_of(code, aligned))
        return 0;

    const Word encoded = nextOf(model, code);
    const Word reads = leavesOf(g, encoded, effort);
    const bool self = std::ranges::any_of(reads, [&](Bit x) { return std::ranges::find(code, x) != code.end(); });
    Word count = self ? code : Word{};
    for (Bit x : reads) {
        if (x == (reset & ~Bit(1)))
            continue;
        if (self && g.node(x).kind == Kind::Input)
            continue;
        if (!aligned(x))
            return 0;
        if (count.empty())
            count = model.value(*g.leafOf(x).symbol);
        if (std::ranges::find(count, x) == count.end())
            return 0;
    }
    if (count.size() != code.size() || !std::ranges::all_of(count, aligned))
        return 0;

    const Word next = nextOf(model, count);
    Functions::Scope scope{.roots = encoded, .states = {count}, .whole = true};
    scope.roots.insert(scope.roots.end(), next.begin(), next.end());
    scope.roots.push_back(reset);
    Functions logic(g, scope, effort);
    logic.set(count, logic.bits[0]);
    logic.run();
    Bdd& bdd = logic.bdd;
    const Fn active = logic.of(reset);
    for (const auto* word : {&encoded, &next})
        for (Bit x : *word)
            if (bdd.both(active, logic.of(x)) != False)
                return 0;

    const Fns loaded = logic.of(next);
    auto equals = [&](const Fns& bits, size_t value) {
        Fn match = True;
        for (size_t i = 0; i < bits.size(); ++i)
            match = bdd.both(match, bits[i] ^ ((value >> i) & 1 ? 0 : 1));
        return match;
    };
    // The OR of possible words is a candidate only. Require all assignments
    // under the guard to give that same value, including rare alternate edges.
    auto unique = [&](Fn guard, const Fns& bits) -> std::optional<size_t> {
        if (guard == False)
            return std::nullopt;
        size_t value = 0;
        for (size_t i = 0; i < bits.size(); ++i)
            if (bdd.both(guard, bits[i]) != False)
                value |= size_t(1) << i;
        if (bdd.both(guard, equals(bits, value) ^ 1) != False)
            return std::nullopt;
        return value;
    };
    const Fns output = self ? logic.bits[0] : logic.of(encoded);
    const size_t limit = size_t(1) << count.size();
    std::vector<bool> seen(limit);
    size_t previous = 0, slot = 0;
    for (size_t i = 0; i < limit; ++i) {
        effort.spend(count.size());
        const Fn here = bdd.both(active ^ 1, equals(logic.bits[0], slot));
        const auto value = unique(here, output);
        if (!value || seen[*value] || (i == 0 ? *value != 0 : !std::has_single_bit(*value ^ previous)))
            return 0;
        seen[*value] = true;
        previous = *value;

        // A state machine stores the code itself. A separate index must
        // count in order. Neither may escape the cycle reached from reset.
        const auto successor = unique(bdd.both(here, equals(loaded, slot) ^ 1), loaded);
        if (!successor)
            return 0;
        if (*successor == 0)
            return i >= 3 && std::has_single_bit(*value) ? i + 1 : 0;
        if (!self && *successor != slot + 1)
            return 0;
        slot = *successor;
    }
    return 0;
}

std::optional<bool> writesWhenFull(BitModel& model, const Word& pointer, const Word& memory, const Word& other_side,
                                   Effort& effort) {
    auto isModelled = [&](Bit x) {
        return model.graph.node(x).kind == Kind::Register && !model.clocking(x).problem &&
               model.graph.node(model.next(x)).kind != Kind::Opaque;
    };
    if (memory.empty() || !std::ranges::all_of(memory, isModelled))
        return std::nullopt;
    const std::unordered_set<Bit> contents(memory.begin(), memory.end());
    std::vector<Change> changes;
    try {
        changes = changesOf(model, memory, effort);
    } catch (const GiveUp&) {
        return std::nullopt;
    }
    std::optional<bool> out = false;
    for (size_t i = 0; i < changes.size() && out != true; i += 64) { // a few at a time, for the limit of the nodes
        const auto some = std::span(changes).subspan(i, std::min<size_t>(64, changes.size() - i));
        std::optional<bool> written;
        try {
            for (const bool whole : {false, true})
                if (written = isWrittenWhileWaiting(model, pointer, contents, some, other_side, whole, effort);
                    written == false)
                    break;
        } catch (const GiveUp&) { // the logic with free variables for a part of it can still show it
        }
        if (written != false)
            out = written;
    }
    return out;
}

std::optional<bool> readsTwice(BitModel& model, const Word& stage, const std::unordered_set<Bit>& own,
                               const Word& second, Effort& effort) {
    const auto& g = model.graph;
    Word loads;
    for (const Bit x : second) {
        if (g.node(x).kind != Kind::Register || model.clocking(x).problem)
            return std::nullopt;
        loads.push_back(model.next(x));
    }
    if (own.empty() || loads.empty())
        return std::nullopt;
    // Only what the stage reaches is followed for each load, as all of them can share a wide condition.
    const std::unordered_set<Bit> first(stage.begin(), stage.end());
    const auto behind = behindOf(g, loads, first, effort);
    std::unordered_set<Bit> loaded;
    Word direct, others;
    for (const Bit x : loads) {
        for (const auto n : coneOf(g, {x}, effort, &behind))
            if (own.contains(n << 1) && !loaded.insert(n << 1).second)
                return true;
        (behind.contains(x >> 1) ? direct : others).push_back(x);
    }
    // What is not modelled can read the stage, too. It decides about a load of the stage; another load can take the
    // stage in through it.
    std::optional<bool> out = false;
    for (const auto* some : {&direct, &others}) {
        Word unmodelled;
        for (const Bit x : leavesOf(g, *some, effort))
            if (g.node(x).kind == Kind::Opaque && !first.contains(x))
                unmodelled.push_back(x);
        const auto decided = isDecidedBy(model, own, std::move(unmodelled), 0, effort);
        if (decided == true && some == &direct)
            return true;
        if (decided != false)
            out = std::nullopt;
    }
    return out;
}

std::vector<int> copiesOf(BitModel& model, const Word& from, const Word& to, Effort& effort) {
    const auto& g = model.graph;
    std::unordered_map<Bit, int> places;
    for (const Bit x : from)
        places.emplace(x, static_cast<int>(places.size()));
    Word loads;
    for (const Bit x : to)
        loads.push_back(g.node(x).kind != Kind::Register || model.clocking(x).problem ? BitGraph::False
                                                                                      : model.ungated(x));
    const auto behind = behindOf(g, loads, {from.begin(), from.end()}, effort);
    std::vector<int> out;
    for (size_t i = 0; i < to.size(); ++i) {
        Bit x = loads[i];
        auto place = places.find(x & ~Bit(1));
        for (Bit next = x; place == places.end(); x = next, place = places.find(x & ~Bit(1))) {
            const auto& node = g.node(x);
            const Bit a = node.a ^ (x & 1), b = node.b ^ (x & 1), c = node.c ^ (x & 1);
            if (node.kind == Kind::Mux && (b == to[i] || c == to[i]))
                next = b == to[i] ? c : b;
            else if (node.kind == Kind::And && behind.contains(a >> 1) != behind.contains(b >> 1))
                next = behind.contains(a >> 1) ? a : b;
            else
                break;
        }
        out.push_back(place != places.end() ? place->second : behind.contains(x >> 1) ? -1 : -2);
    }
    return out;
}

} // namespace sv_cdccheck
