#include <catch2/catch_test_macros.hpp>

#include "ConnectionExtractor.h"
#include "TestUtils.h"

#include <set>
#include <string>

using namespace connect;
using testutils::compileFile;

TEST_CASE("Extractor: a runtime indexed write preserves only feasible comparison paths",
          "[extractor][operand-witness][indexed-write]") {
    auto design = compileFile("sv/indexed_write_witness.sv");
    REQUIRE(design);
    const auto graph = ConnectionExtractor(*design.compilation, "indexed_write_witness").extract();
    std::set<std::string> sinks;
    for (const auto& edge : graph.connections) {
        if (edge.source.portName != "q")
            continue;
        CHECK(edge.source.fullPath() == "indexed_write_witness.u_source.q");
        CHECK(edge.kind == ConnectionKind::Approximate);
        CHECK_FALSE(edge.sourceBits);
        CHECK_FALSE(edge.destBits);
        CHECK(sinks.insert(edge.dest.fullPath()).second);
    }
    CHECK(sinks == std::set<std::string>{
                       "indexed_write_witness.u_source.done",
                       "indexed_write_witness.u_selected.i",
                       "indexed_write_witness.u_negative.i",
                   });
}
