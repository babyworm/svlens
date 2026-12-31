#include "cdc/hold_schedule.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

using namespace sv_cdccheck;

namespace {

// Merge actual edge times over a common period, delaying D by half a tick.
std::string ordered(size_t source, size_t dest) {
    std::vector<std::pair<size_t, char>> events;
    for (size_t i = 0; i < dest; ++i)
        events.emplace_back(2 * source * i, 'S');
    for (size_t i = 0; i < source; ++i)
        events.emplace_back(2 * dest * i + 1, 'D');
    std::ranges::sort(events);
    std::string edges;
    for (const auto& event : events)
        edges += event.second;
    return edges;
}

} // namespace

TEST_CASE("Data-hold schedule: a continuous clock admits every rotation", "[cdc][schedule]") {
    const auto schedule = holdSchedule(10, 13);
    REQUIRE(schedule);
    CHECK(schedule->launch_count == 13);
    CHECK(schedule->capture_count == 10);
    const auto edges = ordered(10, 13);
    REQUIRE(schedule->size() == edges.size());
    for (size_t i = 0; i < edges.size(); ++i) {
        auto rotation = edges.substr(i) + edges.substr(0, i);
        CHECK(schedule->admits(rotation + rotation));
        rotation.back() = rotation.back() == 'S' ? 'D' : 'S';
        CHECK_FALSE(schedule->admits(rotation));
    }
    CHECK_FALSE(schedule->admits("SDDSD"));
    CHECK_FALSE(schedule->admits("SSS"));
    CHECK_FALSE(schedule->admits("SDX"));
    CHECK(schedule->admits(""));
}

TEST_CASE("Data-hold schedule: all reduced ratios match sorted edge timestamps", "[cdc][schedule]") {
    for (size_t s = 1; s < 128; ++s) {
        for (size_t d = 1; d + s <= 128; ++d) {
            if (std::gcd(s, d) != 1)
                continue;
            const auto schedule = holdSchedule(s, d);
            REQUIRE(schedule);
            const auto edges = ordered(s, d);
            REQUIRE(schedule->size() == edges.size());
            REQUIRE(schedule->admits(edges + edges));
            auto wrong = edges;
            wrong.back() = edges.back() == 'S' ? 'D' : 'S';
            REQUIRE_FALSE(schedule->admits(wrong));
        }
    }
}

TEST_CASE("Data-hold schedule: reduce fractional periods before bounding the cycle", "[cdc][schedule]") {
    const auto equal = holdSchedule(0.1, 0.1);
    REQUIRE(equal);
    CHECK(equal->admits("SDSD"));
    CHECK(equal->admits("DSDS"));
    CHECK_FALSE(equal->admits("SDSDD"));
    const auto divided = holdSchedule(39.5808, 9.8952);
    REQUIRE(divided);
    CHECK(divided->size() == 5);
    CHECK(divided->admits("DDDDSDDDD"));
    CHECK_FALSE(divided->admits("DDDDD"));
    const auto tiny = holdSchedule(0.000001, 0.000002);
    REQUIRE(tiny);
    CHECK(tiny->size() == 3);
}

TEST_CASE("Data-hold schedule: reject inexact and unsupported inputs", "[cdc][schedule]") {
    using D = std::numeric_limits<double>;
    for (double period :
         {0., -1., D::infinity(), D::quiet_NaN(), D::max(), D::denorm_min(), 0.0000001, std::nextafter(1., 2.)}) {
        CHECK_FALSE(holdSchedule(period, 1));
        CHECK_FALSE(holdSchedule(1, period));
    }
    CHECK_FALSE(holdSchedule(MaxScheduleEdges, 1));
    CHECK_FALSE(holdSchedule(1, MaxScheduleEdges));
    for (auto [a, b] : {std::pair{79, 9500}, {16383, 1}, {1, 16383}}) {
        const auto schedule = holdSchedule(a, b);
        REQUIRE(schedule);
        const auto edges = ordered(a, b);
        REQUIRE(schedule->admits(edges + edges));
        CHECK_FALSE(schedule->admits(edges + (edges.front() == 'S' ? "D" : "S")));
    }
    CHECK_FALSE(holdSchedule(0.1 + 0.2, 0.3));
}
