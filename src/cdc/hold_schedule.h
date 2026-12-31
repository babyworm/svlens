#pragma once

#include "bdd.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <string_view>

namespace sv_cdccheck {

// Continuous clocks without coincident edges. The reduced periods are
// coprime, so all relative offsets give rotations of the same edge order.
struct HoldSchedule {
    size_t launch_count, capture_count;

    size_t size() const { return launch_count + capture_count; }

    // All starting residues are possible because the periods are coprime.
    // Each observed edge intersects and translates one interval [lo, hi).
    bool admits(std::string_view edges) const {
        size_t lo = 0, hi = size();
        for (char edge : edges) {
            if (edge == 'S') {
                if (lo >= launch_count)
                    return false;
                lo += capture_count;
                hi = std::min(hi, launch_count) + capture_count;
            } else if (edge == 'D') {
                if (hi <= launch_count)
                    return false;
                lo = std::max(lo, launch_count) - launch_count;
                hi -= launch_count;
            } else {
                return false;
            }
        }
        return true;
    }
};

// Append both candidate residue updates and return their valid edge guards.
// A residue in [0, S+D) identifies a rotation of the repeating edge order.
inline std::pair<Fn, Fn> scheduleSteps(Bdd& bdd, const HoldSchedule& schedule, const std::vector<Fn>& phase,
                                       std::vector<Fn>& source, std::vector<Fn>& dest) {
    const auto n = schedule.size();
    // Adding 2^width - k carries exactly when x >= k. Reuse the
    // subtraction for the destination transition and its guard.
    const auto add = [&](size_t delta, std::vector<Fn>* step) {
        Fn carry = False;
        for (const Fn bit : phase) {
            const bool one = delta & 1;
            if (step)
                step->push_back(bdd.differ(bit, carry) ^ Fn(one));
            carry = one ? bdd.either(bit, carry) : bdd.both(bit, carry);
            delta >>= 1;
        }
        return carry;
    };
    const auto modulus = size_t(1) << phase.size();
    const Fn invalid = add(modulus - n, nullptr);
    const Fn atDest = add(modulus - schedule.launch_count, &dest);
    add(schedule.capture_count, &source);
    return {atDest ^ 1, bdd.both(atDest, invalid ^ 1)};
}

constexpr size_t MaxScheduleEdges = 16384;

inline std::optional<HoldSchedule> holdSchedule(double source_ns, double dest_ns) {
    // A rounded ratio can forbid a real transfer. Require an exact
    // round trip through femtoseconds and keep sub-tick precision.
    const auto ticks = [](double ns) -> uint64_t {
        constexpr double scale = 1'000'000;
        if (!(ns > 0 && ns < 0x1p52 / scale))
            return 0;
        const auto fs = static_cast<uint64_t>(std::round(ns * scale));
        return static_cast<double>(fs) / scale == ns ? fs : 0;
    };
    const auto s = ticks(source_ns), d = ticks(dest_ns);
    if (!s || !d)
        return std::nullopt;
    const auto unit = std::gcd(s, d);
    if (s / unit + d / unit > MaxScheduleEdges)
        return std::nullopt;
    return HoldSchedule{static_cast<size_t>(d / unit), static_cast<size_t>(s / unit)};
}

} // namespace sv_cdccheck
