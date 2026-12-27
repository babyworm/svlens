#pragma once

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

    bool launch(size_t phase) const {
        // Advance by the source period after S or subtract the destination
        // period after D. Both updates are identical modulo their sum.
        return phase * capture_count % size() < launch_count;
    }

    bool admits(std::string_view edges) const {
        const auto n = size();
        if (edges.size() > n && edges.substr(n) != edges.substr(0, edges.size() - n))
            return false;
        edges = edges.substr(0, n);
        for (size_t phase = 0; phase < n; ++phase) {
            size_t i = 0;
            while (i < edges.size() && edges[i] == (launch(phase + i) ? 'S' : 'D'))
                ++i;
            if (i == edges.size())
                return true;
        }
        return false;
    }
};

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
    if (s / unit + d / unit > 128)
        return std::nullopt;
    return HoldSchedule{static_cast<size_t>(d / unit), static_cast<size_t>(s / unit)};
}

} // namespace sv_cdccheck
