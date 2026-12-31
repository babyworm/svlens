#pragma once

// Binary decision diagrams: functions of variables, of which equal ones are the same node.

#include <algorithm>
#include <bit>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sv_cdccheck {

// Ends a search without a verdict.
struct GiveUp {
    std::string reason;
    bool final = false;   // for the whole payload, not only for the bits that were searched
    size_t requested = 0; // nonzero only when the next operation exceeded the step budget
    const char* resource = nullptr;
    size_t limit = 0;
};
inline constexpr const char* TooManyStates = "The registers that control the transfer have too many states to search.";

// The steps that a search may still take.
struct Effort {
    size_t left;
    bool shared; // with the other crossings of the run
    void spend(size_t steps) {
        if (steps > left)
            throw GiveUp{shared ? "The search takes too many steps. The crossings of a run share them, so a smaller "
                                  "--top leaves more for each."
                                : TooManyStates,
                         true, steps};
        left -= steps;
    }
};

// A function is a node index with a complement flag in the lowest bit.
using Fn = uint32_t;
constexpr Fn False = 0, True = 1, None = ~Fn(0);

// shortcut: variables keep their order; a search that exceeds the node limit
// ends without a verdict. Reorder them if that becomes common.
class Bdd {
public:
    Bdd(Effort& effort, size_t limit)
        : effort_(&effort), limit_(limit), nodes_{{~0u, False, False}}, table_(MinTable), cache_(MinTable) {}

    Fn variable(uint32_t level) { return make(level, False, True); }
    Fn both(Fn a, Fn b) { return ite(a, b, False); }
    Fn either(Fn a, Fn b) { return ite(a, True, b); }
    Fn differ(Fn a, Fn b) { return ite(a, b ^ 1, b); }
    size_t size() const { return nodes_.size(); }
    uint32_t level(Fn f) const { return nodes_[f >> 1].level; }
    Fn low(Fn f) const { return nodes_[f >> 1].low ^ (f & 1); }
    Fn high(Fn f) const { return nodes_[f >> 1].high ^ (f & 1); }

    Fn ite(Fn f, Fn g, Fn h) {
        if (f & 1) {
            f ^= 1;
            std::swap(g, h);
        }
        if (f == False)
            return h;
        if (g >> 1 == f >> 1)
            g = True ^ (g & 1);
        if (h >> 1 == f >> 1)
            h = False ^ (h & 1);
        if (g == h)
            return g;
        if (g == True && h == False)
            return f;
        if (g == False && h == True)
            return f ^ 1;
        const Fn flip = g & 1;
        g ^= flip;
        h ^= flip;
        const auto slot = hash(f, g, h) & (cache_.size() - 1);
        if (const auto& c = cache_[slot]; c.f == f && c.g == g && c.h == h)
            return c.result ^ flip;
        effort_->spend(1);
        const auto top = std::min({level(f), level(g), level(h)});
        auto part = [&](Fn x, bool side) { return level(x) != top ? x : side ? high(x) : low(x); };
        const Fn lo = ite(part(f, false), part(g, false), part(h, false));
        const Fn hi = ite(part(f, true), part(g, true), part(h, true));
        const Fn result = make(top, lo, hi);
        cache_[hash(f, g, h) & (cache_.size() - 1)] = {f, g, h, result};
        return result ^ flip;
    }

    /// The function without the variables `gone` names: true if some value of them makes it true.
    Fn exists(Fn f, const std::vector<bool>& gone) {
        inner_.restart(nodes_.size());
        return without(f, gone);
    }
    Fn forall(Fn f, const std::vector<bool>& gone) { return exists(f ^ 1, gone) ^ 1; }

    /// Replaces every variable that has an entry other than None, all at once.
    Fn compose(Fn f, const std::vector<Fn>& by) {
        inner_.restart(nodes_.size());
        return replaced(f, by);
    }

    /// The states from which a step can lead to `f`: replaces every variable by its
    /// function in `by`, all at once. The variables in `gone[level]` occur in no function
    /// of a level above it, so they are dropped there: some value of them makes the
    /// result true, or with `all` every value does.
    Fn before(Fn f, const std::vector<Fn>& by, const std::vector<std::vector<bool>>& gone, bool all) {
        outer_.restart(nodes_.size());
        return stepped(f, by, gone, all);
    }

    /// Levels of the variables a function depends on, in order.
    std::set<uint32_t> support(Fn f) const {
        std::set<uint32_t> out;
        std::unordered_set<Fn> seen;
        std::vector<Fn> stack{f >> 1};
        while (!stack.empty()) {
            const Fn n = stack.back();
            stack.pop_back();
            if (!n || !seen.insert(n).second)
                continue;
            out.insert(nodes_[n].level);
            stack.push_back(nodes_[n].low >> 1);
            stack.push_back(nodes_[n].high >> 1);
        }
        return out;
    }

    /// The fewest variables whose values make a function true, given that it can be.
    std::vector<std::pair<uint32_t, bool>> shortest(Fn f) const {
        std::unordered_map<Fn, uint32_t> memo;
        std::vector<std::pair<uint32_t, bool>> out;
        while (f != True) {
            const bool side = length(high(f), memo) < length(low(f), memo);
            out.emplace_back(level(f), side);
            f = side ? high(f) : low(f);
        }
        return out;
    }

    /// Drop temporary nodes since the checkpoint. Remap all roots that
    /// survived the batch, as the trace can revisit any earlier edge.
    void rewind(size_t size, std::span<Fn> keep) {
        std::map<uint32_t, Node> kept; // in order of creation: operands first
        std::vector<Fn> stack(keep.begin(), keep.end());
        while (!stack.empty()) {
            const auto n = stack.back() >> 1;
            stack.pop_back();
            if (n < size || !kept.emplace(n, nodes_[n]).second)
                continue;
            stack.push_back(nodes_[n].low);
            stack.push_back(nodes_[n].high);
        }
        nodes_.resize(size);
        index(std::bit_ceil(std::max(size * 4, MinTable)));
        std::unordered_map<uint32_t, Fn> moved;
        auto map = [&](Fn f) { return f >> 1 < size ? f : moved.at(f >> 1) ^ (f & 1); };
        for (const auto& [n, node] : kept)
            moved.emplace(n, make(node.level, map(node.low), map(node.high)));
        for (Fn& root : keep)
            root = map(root);
    }

private:
    static constexpr size_t MinTable = 1 << 12;
    struct Node {
        uint32_t level;
        Fn low, high; // `low` is never complemented
    };
    struct Entry {
        Fn f = False, g = False, h = False, result = False;
    };
    // The results of one operation, by function.
    class Memo {
    public:
        void restart(size_t nodes) {
            if (at_.size() < 2 * nodes)
                at_.resize(2 * nodes);
            ++round_;
        }
        Fn find(Fn f) const { return at_[f].first == round_ ? at_[f].second : None; }
        void put(Fn f, Fn result) { at_[f] = {round_, result}; }

    private:
        std::vector<std::pair<uint32_t, Fn>> at_;
        uint32_t round_ = 0;
    };

    static size_t hash(uint64_t a, uint64_t b, uint64_t c) {
        uint64_t h = (a << 32 | b) * 0x9E3779B97F4A7C15u;
        h = (h ^ (h >> 29) ^ c) * 0xBF58476D1CE4E5B9u;
        return size_t(h ^ (h >> 32));
    }

    void index(size_t slots) {
        table_.assign(slots, 0);
        cache_.assign(slots, {});
        for (uint32_t n = 1; n < nodes_.size(); ++n) {
            auto i = hash(nodes_[n].level, nodes_[n].low, nodes_[n].high) & (slots - 1);
            while (table_[i])
                i = (i + 1) & (slots - 1);
            table_[i] = n;
        }
    }

    Fn make(uint32_t level, Fn low, Fn high) {
        if (low == high)
            return low;
        const Fn flip = low & 1;
        low ^= flip;
        high ^= flip;
        if (nodes_.size() * 2 >= table_.size())
            index(table_.size() * 2);
        auto i = hash(level, low, high) & (table_.size() - 1);
        for (; table_[i]; i = (i + 1) & (table_.size() - 1)) {
            const auto& n = nodes_[table_[i]];
            if (n.level == level && n.low == low && n.high == high)
                return table_[i] << 1 | flip;
        }
        if (nodes_.size() >= limit_)
            throw GiveUp{TooManyStates, false, 0, "bdd_nodes", limit_};
        table_[i] = uint32_t(nodes_.size());
        nodes_.push_back({level, low, high});
        return Fn(nodes_.size() - 1) << 1 | flip;
    }

    Fn without(Fn f, const std::vector<bool>& gone) {
        if (f < 2)
            return f;
        if (const Fn known = inner_.find(f); known != None)
            return known;
        effort_->spend(1);
        const auto at = level(f);
        const bool drop = at < gone.size() && gone[at];
        const Fn lo = without(low(f), gone);
        const Fn out = drop && lo == True ? True
                       : drop             ? either(lo, without(high(f), gone))
                                          : make(at, lo, without(high(f), gone));
        inner_.put(f, out);
        return out;
    }

    Fn replaced(Fn f, const std::vector<Fn>& by) {
        if (f < 2)
            return f;
        const Fn flip = f & 1;
        f ^= flip;
        if (const Fn known = inner_.find(f); known != None)
            return known ^ flip;
        effort_->spend(1);
        const auto at = level(f);
        const Fn choice = at < by.size() ? by[at] : None;
        Fn out;
        if (choice < 2)
            out = replaced(choice ? high(f) : low(f), by);
        else {
            const Fn lo = replaced(low(f), by), hi = replaced(high(f), by);
            out = ite(choice == None ? variable(at) : choice, hi, lo);
        }
        inner_.put(f, out);
        return out ^ flip;
    }

    Fn stepped(Fn f, const std::vector<Fn>& by, const std::vector<std::vector<bool>>& gone, bool all) {
        if (f < 2)
            return f;
        if (const Fn known = outer_.find(f); known != None)
            return known;
        effort_->spend(1);
        const auto at = level(f);
        Fn out;
        if (by[at] < 2)
            out = stepped(by[at] ? high(f) : low(f), by, gone, all);
        else {
            const Fn lo = stepped(low(f), by, gone, all), hi = stepped(high(f), by, gone, all);
            out = ite(by[at], hi, lo);
        }
        // This level still owns the quantifier when one branch is dead.
        if (!gone[at].empty())
            out = all ? forall(out, gone[at]) : exists(out, gone[at]);
        outer_.put(f, out);
        return out;
    }

    uint32_t length(Fn f, std::unordered_map<Fn, uint32_t>& memo) const {
        if (f < 2)
            return f == True ? 0 : 1u << 30;
        if (const auto it = memo.find(f); it != memo.end())
            return it->second;
        const auto out = 1 + std::min(length(low(f), memo), length(high(f), memo));
        memo.emplace(f, out);
        return out;
    }

    Effort* effort_;
    size_t limit_;
    std::vector<Node> nodes_;
    std::vector<uint32_t> table_; // open-addressing index of the nodes
    std::vector<Entry> cache_;
    Memo inner_, outer_; // `before` needs one of its own, as it calls the other operations
};

} // namespace sv_cdccheck
