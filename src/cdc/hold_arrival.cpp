#include "hold_search.h"

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <numeric>
#include <ranges>
#include <unordered_map>

namespace sv_cdccheck {
namespace {

// Enumerate the arrivals and side inputs in parallel. Each use of the
// trigger gets one variable, before applying the edge's complement.
constexpr unsigned MaxPins = 4, MaxSide = 7;
using Table = std::bitset<1u << (MaxPins + MaxSide)>;

struct Term {
    Table values;
    std::string expression;
};

std::shared_ptr<HoldCheck::ArrivalProbe> probe(const BitGraph& graph, Bit root, const std::vector<uint32_t>& cone,
                                               const std::vector<ArrivalInput>& inputs, const ArrivalInput& trigger) {
    static const auto vars = [] {
        std::array<Table, MaxPins + MaxSide> patterns;
        for (size_t i = 0; i < patterns.size(); ++i)
            for (size_t j = 0; j < patterns[i].size(); ++j)
                patterns[i][j] = (j >> i) & 1u;
        return patterns;
    }();
    std::unordered_map<Bit, Term> terms;
    terms.emplace(BitGraph::False, Term{{}, "0"});
    std::vector<const ArrivalInput*> fixed;
    for (const auto& pin : inputs)
        if (pin.bit != trigger.bit) {
            terms.emplace(pin.bit, Term{vars[MaxPins + fixed.size()], pin.name});
            fixed.push_back(&pin);
        }
    unsigned pins = 0;
    auto get = [&](Bit x) -> Term {
        Term t;
        if ((x & ~Bit(1)) == trigger.bit) {
            if (pins >= MaxPins) {
                ++pins;
                return {};
            }
            t = {vars[pins], "@" + std::to_string(pins + 1)};
            ++pins;
        } else {
            t = terms.at(x & ~Bit(1));
        }
        if (x & 1) {
            t.values.flip();
            t.expression = "~" + t.expression;
        }
        return t;
    };
    using Kind = BitGraph::Kind;
    for (auto id : cone) {
        const auto& node = graph.node(id << 1);
        if (node.kind == Kind::Constant || BitGraph::isLeaf(node))
            continue;
        const auto a = get(node.a);
        const auto b = get(node.b);
        auto& dest = terms[id << 1];
        if (node.kind == Kind::Mux) {
            const auto c = get(node.c);
            dest = {(a.values & b.values) | (~a.values & c.values),
                    "(" + a.expression + " ? " + b.expression + " : " + c.expression + ")"};
        } else {
            const bool both = node.kind == Kind::And;
            dest = {both ? a.values & b.values : a.values ^ b.values,
                    "(" + a.expression + (both ? " & " : " ^ ") + b.expression + ")"};
        }
        if (pins > MaxPins || dest.expression.size() > 512)
            return {};
    }
    if (pins < 2)
        return {};
    const auto output = get(root);
    const auto& d = output.values;
    // The first and last samples have coherent pin values. For a
    // condition, require that flipping just this source bit eliminates
    // the transient at every point of the same arrival order.
    const unsigned last = (1u << pins) - 1;
    std::vector<unsigned> order(pins);
    std::iota(order.begin(), order.end(), 1u);
    for (unsigned assignment = 0; assignment < (1u << fixed.size()); ++assignment) {
        const auto base = assignment << MaxPins;
        if (d[base] != d[base | last])
            continue;
        unsigned candidates = 0;
        bool allowed = true;
        for (size_t j = 0; j < fixed.size(); ++j) {
            const auto& pin = *fixed[j];
            if (pin.level && *pin.level != bool(assignment & (1u << j)))
                allowed = false;
            if (pin.source && !pin.level)
                candidates |= 1u << j;
        }
        if (!allowed || (!trigger.source && !candidates))
            continue;
        do {
            unsigned mask = base;
            auto flips = candidates;
            auto check = [&] {
                for (size_t i = 0; i < fixed.size(); ++i)
                    if (d[mask ^ (1u << (MaxPins + i))] != d[base])
                        flips &= ~(1u << i);
            };
            std::string trace(1, d[base] ? '1' : '0');
            check();
            for (auto index : order) {
                mask |= 1u << (index - 1);
                check();
                trace += d[mask] ? '1' : '0';
            }
            if (trace.find_first_not_of(trace.front()) == std::string::npos || (!trigger.source && !flips))
                continue;
            auto result = std::make_shared<HoldCheck::ArrivalProbe>();
            result->trigger = result->source_bit = trigger.name;
            result->expression = output.expression;
            result->order = order;
            result->d = trace;
            if (!trigger.source) {
                result->source_bit = fixed[std::countr_zero(flips)]->name;
                result->flipped_d.assign(trace.size(), trace.front());
            }
            for (size_t j = 0; j < fixed.size(); ++j)
                result->fixed_inputs.push_back({fixed[j]->name, bool(assignment & (1u << j))});
            return result;
        } while (std::next_permutation(order.begin(), order.end()));
    }
    return {};
}

} // namespace

std::shared_ptr<HoldCheck::ArrivalProbe> probeArrivals(const BitGraph& graph, Bit root,
                                                       const std::vector<uint32_t>& cone,
                                                       const std::vector<ArrivalInput>& inputs) {
    if (inputs.size() > MaxSide + 1 || std::ranges::none_of(inputs, &ArrivalInput::source))
        return {};
    for (bool source : {true, false})
        for (const auto& pin : inputs)
            if (pin.trigger && pin.source == source)
                if (auto result = probe(graph, root, cone, inputs, pin))
                    return result;
    return {};
}

} // namespace sv_cdccheck
