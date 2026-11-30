#pragma once

#include <algorithm>
#include <array>
#include <climits>
#include <unordered_map>
#include <vector>

namespace connect {

// Reduced ordered decision diagrams for bounded, two-state local proofs.
// Unknown is an unsupported expression, never a decision variable.
class WitnessDecisionDiagram {
public:
    using Bit = int;
    static constexpr Bit unknown = -1;
    static constexpr Bit zero = 0;
    static constexpr Bit one = 1;
    struct Node {
        int variable;
        Bit low, high;
    };
    const Node& node(Bit bit) const { return nodes.at(bit); }
    bool full() const { return operations.size() >= limit || unique.size() >= limit; }
    Bit variable() { return make(variableCount++, zero, one); }
    Bit negate(Bit a) { return select(a, zero, one); }
    Bit both(Bit a, Bit b) { return select(a, b, zero); }
    Bit either(Bit a, Bit b) { return select(a, one, b); }
    Bit xorOf(Bit a, Bit b) { return select(a, negate(b), b); }

    Bit select(Bit c, Bit yes, Bit no) {
        if (c == one || yes == no)
            return yes;
        if (c == zero)
            return no;
        if (yes == one && no == zero)
            return c;
        if (c == unknown || yes == unknown || no == unknown)
            return unknown;
        Key key{c, yes, no};
        if (auto it = operations.find(key); it != operations.end())
            return it->second;
        if (operations.size() >= limit)
            return unknown;
        int v = std::min({nodes[c].variable, nodes[yes].variable, nodes[no].variable});
        auto branch = [&](Bit bit, bool high) {
            const auto n = nodes[bit];
            return n.variable == v ? (high ? n.high : n.low) : bit;
        };
        Bit low = select(branch(c, false), branch(yes, false), branch(no, false));
        Bit high = select(branch(c, true), branch(yes, true), branch(no, true));
        Bit result = make(v, low, high);
        operations.emplace(key, result);
        return result;
    }

    Bit restrictBit(Bit f, int variable, bool high) {
        if (f < 2 || nodes[f].variable > variable)
            return f;
        auto n = nodes[f];
        if (n.variable == variable)
            return high ? n.high : n.low;
        Key key{f, variable, high};
        if (auto it = cofactors.find(key); it != cofactors.end())
            return it->second;
        auto result = make(n.variable, restrictBit(n.low, variable, high), restrictBit(n.high, variable, high));
        if (cofactors.size() < limit)
            cofactors.emplace(key, result);
        return result;
    }

private:
    using Key = std::array<int, 3>;
    struct Hash {
        size_t operator()(const Key& k) const {
            size_t h = static_cast<unsigned>(k[0]);
            for (size_t i = 1; i < k.size(); ++i)
                h = h * 1000003u + static_cast<unsigned>(k[i]);
            return h;
        }
    };
    // Bound memory per local interface. Exhaustion only loses proofs.
    static constexpr size_t limit = 250000;
    std::unordered_map<Key, Bit, Hash> unique, operations, cofactors;
    std::vector<Node> nodes{{INT_MAX, 0, 0}, {INT_MAX, 1, 1}};
    int variableCount = 0;
    Bit make(int variable, Bit low, Bit high) {
        if (low == high)
            return low;
        if (low == unknown || high == unknown || unique.size() >= limit)
            return unknown;
        auto [it, added] = unique.emplace(Key{variable, low, high}, static_cast<int>(nodes.size()));
        if (added)
            nodes.push_back({variable, low, high});
        return it->second;
    }
};
} // namespace connect
