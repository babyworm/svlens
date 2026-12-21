#include <catch2/catch_test_macros.hpp>
#include "sv-cdccheck/declaration.h"
#include "sv-cdccheck/waiver.h"

using namespace sv_cdccheck;

TEST_CASE("CDC WaiverManager: parses exact crossing waiver", "[cdc][waiver]") {
    WaiverManager mgr;
    std::string yaml = R"(
waivers:
  - id: WAIVE-001
    crossing: "top.u_a.sig -> top.u_b.sig"
    reason: "known safe"
    owner: "alice@test.com"
)";

    REQUIRE(mgr.loadString(yaml));
    REQUIRE(mgr.getWaivers().size() == 1);
    CHECK(mgr.getWaivers()[0].id == "WAIVE-001");
    CHECK(mgr.isWaived("top.u_a.sig", "top.u_b.sig"));
    CHECK_FALSE(mgr.isWaived("top.u_a.sig", "top.u_c.sig"));
}

TEST_CASE("CDC WaiverManager: pattern waiver matches either source or dest", "[cdc][waiver]") {
    WaiverManager mgr;
    std::string yaml = R"(
waivers:
  - id: WAIVE-DBG
    pattern: "top.u_debug.*"
    reason: "debug-only"
)";

    REQUIRE(mgr.loadString(yaml));
    CHECK(mgr.isWaived("top.u_debug.foo", "top.u_core.bar"));
    CHECK(mgr.isWaived("top.u_core.bar", "top.u_debug.baz"));
    CHECK_FALSE(mgr.isWaived("top.u_core.a", "top.u_core.b"));
}

TEST_CASE("CDC WaiverManager: missing file returns false", "[cdc][waiver]") {
    WaiverManager mgr;
    CHECK_FALSE(mgr.loadFile("/nonexistent/waiver.yaml"));
}

TEST_CASE("CDC DeclarationManager: signal matches the source only", "[cdc][declaration]") {
    DeclarationManager mgr;
    REQUIRE(mgr.loadString(R"(
declarations:
  - id: DECL-001
    kind: quasi-static
    signal: "top.u_otp_ctrl.*.dout_gate_q"
    reason: "written once at init"
    owner: "alice"
    date: "2026-12-21"
)"));
    REQUIRE(mgr.getDeclarations().size() == 1);
    CHECK(mgr.getDeclarations()[0].kind == "quasi-static");
    CHECK(mgr.findDeclarationIndices("top.u_otp_ctrl.gen.dout_gate_q", "top.u_core.q").size() == 1);
    // The same name on the destination side is not the declared source.
    CHECK(mgr.findDeclarationIndices("top.u_core.q", "top.u_otp_ctrl.gen.dout_gate_q").empty());
}

TEST_CASE("CDC DeclarationManager: pattern and crossing selectors", "[cdc][declaration]") {
    DeclarationManager mgr;
    REQUIRE(mgr.loadString(R"(
declarations:
  - id: DECL-PAT
    kind: async-input
    pattern: "top.u_intr.*"
    reason: "level held until serviced"
  - id: DECL-X
    kind: protocol-assumed
    crossing: "top.a.q -> top.b.*"
    reason: "bundled data held by the rdy protocol"
)"));
    CHECK(mgr.findDeclarationIndices("top.u_intr.intr_o", "top.u_plic.src_q") == std::vector<size_t>{0});
    CHECK(mgr.findDeclarationIndices("top.u_plic.src_q", "top.u_intr.intr_o") == std::vector<size_t>{0});
    CHECK(mgr.findDeclarationIndices("top.a.q", "top.b.data_q") == std::vector<size_t>{1});
    CHECK(mgr.findDeclarationIndices("top.a.q", "top.c.data_q").empty());
    CHECK(mgr.findDeclarationIndices("top.x.q", "top.y.q").empty());
}

TEST_CASE("CDC DeclarationManager: empty list loads, empty document does not", "[cdc][declaration]") {
    DeclarationManager mgr;
    CHECK(mgr.loadString("declarations: []\n"));
    CHECK(mgr.getDeclarations().empty());
    CHECK_FALSE(mgr.loadString("# nothing here\n"));
    CHECK(mgr.error().find("empty YAML document") != std::string::npos);
    CHECK_FALSE(mgr.loadFile("/nonexistent/declarations.yaml"));
}

TEST_CASE("CDC DeclarationManager: ids are unique after trimming within one file", "[cdc][declaration]") {
    DeclarationManager mgr;
    CHECK_FALSE(mgr.loadString(R"(
declarations:
  - {id: D1, kind: quasi-static, signal: top.cfg, reason: stable}
  - {id: " D1 ", kind: async-input, signal: top.irq, reason: held}
)"));
    CHECK(mgr.error().find("declaration entry #2 (id D1): duplicate id") != std::string::npos);
    CHECK(mgr.getDeclarations().empty());
    REQUIRE(mgr.loadString("declarations: [{id: D1, kind: async-input, signal: top.irq, reason: held}]"));
    CHECK(mgr.getDeclarations().size() == 1);
}

TEST_CASE("CDC DeclarationManager: invalid entries are rejected", "[cdc][declaration]") {
    DeclarationManager mgr;
    // Empty reason.
    CHECK_FALSE(
        mgr.loadString("declarations:\n  - id: D1\n    kind: quasi-static\n    signal: \"top.q\"\n    reason: \"\"\n"));
    CHECK(mgr.error().find("empty 'reason'") != std::string::npos);
    // Unknown kind.
    CHECK_FALSE(mgr.loadString(
        "declarations:\n  - id: D1\n    kind: false-path\n    signal: \"top.q\"\n    reason: \"timing\"\n"));
    CHECK(mgr.error().find("unknown kind 'false-path'") != std::string::npos);
    // Missing kind.
    CHECK_FALSE(mgr.loadString("declarations:\n  - id: D1\n    signal: \"top.q\"\n    reason: \"x\"\n"));
    CHECK(mgr.error().find("has no 'kind'") != std::string::npos);
    // Unknown key.
    CHECK_FALSE(mgr.loadString(
        "declarations:\n  - id: D1\n    kind: quasi-static\n    signal: \"top.q\"\n    reason: \"x\"\n    bogus: 1\n"));
    CHECK(mgr.error().find("unknown key 'bogus'") != std::string::npos);
    // No selector.
    CHECK_FALSE(mgr.loadString("declarations:\n  - id: D1\n    kind: quasi-static\n    reason: \"x\"\n"));
    CHECK(mgr.error().find("needs a 'signal'") != std::string::npos);
    // No id.
    CHECK_FALSE(mgr.loadString("declarations:\n  - kind: quasi-static\n    signal: \"top.q\"\n    reason: \"x\"\n"));
    CHECK(mgr.error().find("has no 'id'") != std::string::npos);
    // Crossing without an arrow.
    CHECK_FALSE(mgr.loadString(
        "declarations:\n  - id: D1\n    kind: quasi-static\n    crossing: \"top.q\"\n    reason: \"x\"\n"));
    CHECK(mgr.error().find("must have the form 'source -> dest'") != std::string::npos);
}

TEST_CASE("CDC DeclarationManager: a waiver file is named as such", "[cdc][declaration]") {
    DeclarationManager mgr;
    CHECK_FALSE(mgr.loadString("waivers:\n  - id: W1\n    pattern: \"top.*\"\n    reason: \"x\"\n"));
    CHECK(mgr.error().find("this looks like a waiver file -- pass it with --waiver, not --declare") !=
          std::string::npos);
    WaiverManager waivers;
    CHECK_FALSE(waivers.loadString(
        "declarations:\n  - id: D1\n    kind: quasi-static\n    signal: \"top.q\"\n    reason: \"x\"\n"));
    CHECK(waivers.error().find("this looks like a declaration file -- pass it with --declare, not --waiver") !=
          std::string::npos);
}
