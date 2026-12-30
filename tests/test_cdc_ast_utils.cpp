// Direct unit tests for sv_cdccheck::splitAssignmentByLHS — the
// shared helper extracted in Round 7 to cover the ZipCPU concat-LHS
// 2-FF sync idiom. These tests are TDD-style locks: the previous
// regression coverage was end-to-end (golden fixtures + ZipCPU
// afifo upstream); this suite asserts the (lhs_name, rhs_signals)
// emission contract directly so future rule refinements can be
// done red-first.
//
// Each test compiles a tiny module containing exactly one
// always_ff with one nonblocking assignment, walks the AST to grab
// the AssignmentExpression, then asks splitAssignmentByLHS to
// split it and accumulates the emissions in a vector.

#include <catch2/catch_test_macros.hpp>

#include "TestHelpersCdc.h"
#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/statements/ConditionalStatements.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using sv_cdccheck::splitAssignmentByLHS;

struct Emit {
    std::string lhs;
    std::vector<std::string> rhs;
};

// Walks a Statement tree and pushes every AssignmentExpression into out.
void collectAssignmentExprs(
    const slang::ast::Statement& stmt,
    std::vector<const slang::ast::AssignmentExpression*>& out)
{
    using namespace slang::ast;
    switch (stmt.kind) {
        case StatementKind::ExpressionStatement: {
            auto& es = stmt.as<ExpressionStatement>();
            if (es.expr.kind == ExpressionKind::Assignment)
                out.push_back(&es.expr.as<AssignmentExpression>());
            break;
        }
        case StatementKind::Timed:
            collectAssignmentExprs(stmt.as<TimedStatement>().stmt, out);
            break;
        case StatementKind::Block:
            collectAssignmentExprs(stmt.as<BlockStatement>().body, out);
            break;
        case StatementKind::List:
            for (auto* c : stmt.as<StatementList>().list)
                if (c) collectAssignmentExprs(*c, out);
            break;
        case StatementKind::Conditional: {
            auto& c = stmt.as<ConditionalStatement>();
            collectAssignmentExprs(c.ifTrue, out);
            if (c.ifFalse) collectAssignmentExprs(*c.ifFalse, out);
            break;
        }
        default: break;
    }
}

// Every AssignmentExpression in every always_ff of the compiled tops.
std::vector<const slang::ast::AssignmentExpression*>
alwaysAssignments(const testutils::cdc::InlineCompileResult& compiled) {
    std::vector<const slang::ast::AssignmentExpression*> assigns;
    for (const auto* inst : compiled.compilation->getRoot().topInstances) {
        for (auto& body_member : inst->body.members()) {
            if (body_member.kind != slang::ast::SymbolKind::ProceduralBlock)
                continue;
            auto& block = body_member.as<slang::ast::ProceduralBlockSymbol>();
            collectAssignmentExprs(block.getBody(), assigns);
        }
    }
    return assigns;
}

// Compile `src`, find every AssignmentExpression in every always_ff,
// run splitAssignmentByLHS, and return the accumulated emissions.
std::vector<Emit> collectEmissions(const std::string& src, const std::string& tag) {
    auto compiled = testutils::cdc::compileInlineSV(src, tag);
    REQUIRE(compiled);

    const auto assigns = alwaysAssignments(compiled);
    REQUIRE_FALSE(assigns.empty());

    std::vector<Emit> emissions;
    for (auto* a : assigns) {
        splitAssignmentByLHS(*a,
            [&emissions](std::string lhs, std::vector<std::string> rhs) {
                emissions.push_back({std::move(lhs), std::move(rhs)});
            });
    }
    return emissions;
}

} // namespace

TEST_CASE("splitAssignmentByLHS: NamedValue LHS emits one pair",
          "[cdc][ast_utils][split]") {
    auto emits = collectEmissions(R"(
        module nv (input logic clk, input logic d);
            logic q;
            always_ff @(posedge clk) q <= d;
        endmodule
    )", "split_nv");
    REQUIRE(emits.size() == 1);
    CHECK(emits[0].lhs == "q");
    REQUIRE(emits[0].rhs.size() == 1);
    CHECK(emits[0].rhs[0] == "d");
}

TEST_CASE("splitAssignmentByLHS: paired width-matched concat is positional",
          "[cdc][ast_utils][split]") {
    // {a, b} <= {c, d} -- ZipCPU afifo idiom. Positional matching
    // means a sees only c, b sees only d. NO false a<-d edge.
    auto emits = collectEmissions(R"(
        module pos (input logic clk, input logic c, d);
            logic a, b;
            always_ff @(posedge clk) {a, b} <= {c, d};
        endmodule
    )", "split_pos");
    REQUIRE(emits.size() == 2);
    // The slang Concatenation walks operands MSB-first, so the
    // emission order matches the source order: a (first), b (second).
    CHECK(emits[0].lhs == "a");
    REQUIRE(emits[0].rhs.size() == 1);
    CHECK(emits[0].rhs[0] == "c");
    CHECK(emits[1].lhs == "b");
    REQUIRE(emits[1].rhs.size() == 1);
    CHECK(emits[1].rhs[0] == "d");
}

TEST_CASE("splitAssignmentByLHS: RHS not a concat falls back to broadcast",
          "[cdc][ast_utils][split]") {
    // {a, b} <= {2{e}} — RHS is a single Replication expression,
    // not a positional Concatenation against the LHS. Fall back
    // to broadcasting the full RHS fanin (e) to each LHS operand.
    auto emits = collectEmissions(R"(
        module bcast (input logic clk, input logic e);
            logic a, b;
            always_ff @(posedge clk) {a, b} <= {2{e}};
        endmodule
    )", "split_bcast");
    REQUIRE(emits.size() == 2);
    CHECK(emits[0].lhs == "a");
    REQUIRE(emits[0].rhs.size() == 1);
    CHECK(emits[0].rhs[0] == "e");
    CHECK(emits[1].lhs == "b");
    REQUIRE(emits[1].rhs.size() == 1);
    CHECK(emits[1].rhs[0] == "e");
}

TEST_CASE("splitAssignmentByLHS: arity mismatch falls back to broadcast",
          "[cdc][ast_utils][split]") {
    // {a, b} (2 ops) <= {1'b0, c, d} (3 ops, total 3 bits) —
    // arity mismatch on the operand list. Even though widths
    // could be made to match, the helper requires same arity for
    // the positional path. Falls back to broadcast: a and b each
    // see fanin {c, d} (the literal 1'b0 contributes no name).
    auto emits = collectEmissions(R"(
        module amis (input logic clk, input logic c, d);
            logic a, b;
            always_ff @(posedge clk) {a, b} <= {1'b0, c, d};
        endmodule
    )", "split_amis");
    REQUIRE(emits.size() == 2);
    CHECK(emits[0].lhs == "a");
    CHECK(emits[1].lhs == "b");
    // Both operands receive the broadcast fanin -- order of names
    // mirrors the order they appear in the RHS expression.
    REQUIRE(emits[0].rhs.size() == 2);
    REQUIRE(emits[1].rhs.size() == 2);
    CHECK(emits[0].rhs == std::vector<std::string>{"c", "d"});
    CHECK(emits[1].rhs == std::vector<std::string>{"c", "d"});
}

TEST_CASE("splitAssignmentByLHS: width mismatch falls back to broadcast",
          "[cdc][ast_utils][split]") {
    // {a (1-bit), b (1-bit)} <= {c (2-bit), d (1-bit) -- truncated} —
    // arity 2 vs 2 but per-position widths don't all match. Falls
    // back to broadcast.
    auto emits = collectEmissions(R"(
        module wmis (input logic clk, input logic [1:0] c, input logic d);
            logic a, b;
            always_ff @(posedge clk) {a, b} <= {c, d};
        endmodule
    )", "split_wmis");
    REQUIRE(emits.size() == 2);
    CHECK(emits[0].lhs == "a");
    CHECK(emits[1].lhs == "b");
    REQUIRE(emits[0].rhs.size() == 2);
    CHECK(emits[0].rhs == std::vector<std::string>{"c", "d"});
    REQUIRE(emits[1].rhs.size() == 2);
    CHECK(emits[1].rhs == std::vector<std::string>{"c", "d"});
}

TEST_CASE("splitAssignmentByLHS: single-element concat is positional",
          "[cdc][ast_utils][split]") {
    // {a} <= {d} — degenerate but should still go through the
    // positional path: arity 1 vs 1, widths match, emit one pair.
    auto emits = collectEmissions(R"(
        module se (input logic clk, input logic d);
            logic a;
            always_ff @(posedge clk) {a} <= {d};
        endmodule
    )", "split_se");
    REQUIRE(emits.size() == 1);
    CHECK(emits[0].lhs == "a");
    REQUIRE(emits[0].rhs.size() == 1);
    CHECK(emits[0].rhs[0] == "d");
}

TEST_CASE("splitAssignmentByLHS: bit-select LHS resolves to base register",
          "[cdc][ast_utils][split][bitsel]") {
    // {a, b[0]} <= {c, d} — b[0] is an ElementSelect over the
    // multi-bit register `b`. The CDC connectivity tracker should
    // record that `b` (the whole register) receives `d` on bit 0,
    // i.e., emit (a, [c]) and (b, [d]). The over-conservative
    // option of dropping bit-select LHS misses real CDC crossings
    // when a multi-bit register has any bit fed from a different
    // domain.
    auto emits = collectEmissions(R"(
        module bsel (input logic clk, input logic c, d);
            logic a;
            logic [1:0] b;
            always_ff @(posedge clk) {a, b[0]} <= {c, d};
        endmodule
    )", "split_bsel");
    REQUIRE(emits.size() == 2);
    CHECK(emits[0].lhs == "a");
    REQUIRE(emits[0].rhs.size() == 1);
    CHECK(emits[0].rhs[0] == "c");
    CHECK(emits[1].lhs == "b");
    REQUIRE(emits[1].rhs.size() == 1);
    CHECK(emits[1].rhs[0] == "d");
}

TEST_CASE("splitAssignmentByLHS: 5-level deep nested concat works without crashing",
          "[cdc][ast_utils][split][depth_guard]") {
    // Round 14 US-D01: lock the recursive depth-guard behavior in
    // splitConcatPair. A 5-level paired concat is well within the
    // kMaxConcatDepth=64 bound, so it must split positionally and
    // emit ALL leaves. This test exercises the deep-recursion path
    // without requiring 64-deep input (which would be impractical
    // to construct).
    auto emits = collectEmissions(R"(
        module deep5 (input logic clk, input logic a0, b0, c0, d0,
                                                  e0, f0, g0, h0,
                                                  a1, b1, c1, d1,
                                                  e1, f1, g1, h1);
            logic la, lb, lc, ld, le, lf, lg, lh;
            // Five concat brace levels: outermost wraps two 4-level
            // subtrees; each subtree wraps two 3-level subtrees; etc.
            always_ff @(posedge clk)
                {{{{{la,lb},{lc,ld}}, {{le,lf},{lg,lh}}}}} <=
                {{{{{a0,b0},{c0,d0}}, {{e0,f0},{g0,h0}}}}};
        endmodule
    )", "split_deep5");
    REQUIRE(emits.size() == 8);
    CHECK(emits[0].lhs == "la"); CHECK(emits[0].rhs[0] == "a0");
    CHECK(emits[3].lhs == "ld"); CHECK(emits[3].rhs[0] == "d0");
    CHECK(emits[7].lhs == "lh"); CHECK(emits[7].rhs[0] == "h0");
}

TEST_CASE("splitAssignmentByLHS: nested LHS with width-mismatch falls back to broadcast",
          "[cdc][ast_utils][split][nested_broadcast]") {
    // Architect Round 13 recommendation: lock the broadcast
    // fallback path's recursive LHS walk. When inner widths don't
    // match the per-position widths, splitConcatPair falls back to
    // the broadcast branch which uses a local lambda to walk
    // nested concats and emit each leaf with the full RHS fanin.
    auto emits = collectEmissions(R"(
        module nestbcast (input logic clk,
                          input logic [3:0] wide_in);
            logic a, b, c, d;
            // 2-level LHS but RHS is a single signal (NOT a concat),
            // so positional matching fails -> broadcast walks the
            // nested LHS tree and names each leaf.
            always_ff @(posedge clk) {{a, b}, {c, d}} <= wide_in;
        endmodule
    )", "split_nestbcast");
    REQUIRE(emits.size() == 4);
    CHECK(emits[0].lhs == "a");
    CHECK(emits[1].lhs == "b");
    CHECK(emits[2].lhs == "c");
    CHECK(emits[3].lhs == "d");
    // Every leaf gets the full RHS fanin (single signal "wide_in").
    for (const auto& e : emits) {
        REQUIRE(e.rhs.size() == 1);
        CHECK(e.rhs[0] == "wide_in");
    }
}

TEST_CASE("splitAssignmentByLHS: 3-level nested concat LHS recurses fully",
          "[cdc][ast_utils][split][nested3]") {
    // Round 13 US-C01. The Round 12 LOW finding noted that the
    // nested-concat path is hand-inlined for 2 levels only; a
    // 3-level pattern `{{{a,b},{c,d}},{e,f}}` would fall through
    // to broadcast, losing per-position fanin information. After
    // the recursive refactor each leaf gets its matching RHS slice.
    auto emits = collectEmissions(R"(
        module nest3 (input logic clk, input logic x, y, z, w, p, q);
            logic a, b, c, d, e, f;
            always_ff @(posedge clk) {{{a,b},{c,d}},{e,f}} <= {{{x,y},{z,w}},{p,q}};
        endmodule
    )", "split_nest3");
    REQUIRE(emits.size() == 6);
    CHECK(emits[0].lhs == "a"); CHECK(emits[0].rhs[0] == "x");
    CHECK(emits[1].lhs == "b"); CHECK(emits[1].rhs[0] == "y");
    CHECK(emits[2].lhs == "c"); CHECK(emits[2].rhs[0] == "z");
    CHECK(emits[3].lhs == "d"); CHECK(emits[3].rhs[0] == "w");
    CHECK(emits[4].lhs == "e"); CHECK(emits[4].rhs[0] == "p");
    CHECK(emits[5].lhs == "f"); CHECK(emits[5].rhs[0] == "q");
}

TEST_CASE("splitAssignmentByLHS: nested concat LHS recurses into operands",
          "[cdc][ast_utils][split][nested]") {
    // Code-reviewer Round 8 Finding #4 (MEDIUM). Nested concat
    // LHS like `{a, {b, c}} <= {x, {y, z}}` is legal SystemVerilog
    // and appears in shift-register sync chains. Before this fix,
    // extractLHSBaseName returned "" for the inner concatenation
    // operand and the entire `{b, c}` subgroup was silently
    // dropped from connectivity. Result: a CDC crossing through
    // `b` or `c` would be missed without diagnostic.
    auto emits = collectEmissions(R"(
        module nest (input logic clk, input logic x, y, z);
            logic a, b, c;
            always_ff @(posedge clk) {a, {b, c}} <= {x, {y, z}};
        endmodule
    )", "split_nest");
    // Three emissions: (a, [x]), (b, [y]), (c, [z]).
    REQUIRE(emits.size() == 3);
    CHECK(emits[0].lhs == "a");
    REQUIRE(emits[0].rhs.size() == 1);
    CHECK(emits[0].rhs[0] == "x");
    CHECK(emits[1].lhs == "b");
    REQUIRE(emits[1].rhs.size() == 1);
    CHECK(emits[1].rhs[0] == "y");
    CHECK(emits[2].lhs == "c");
    REQUIRE(emits[2].rhs.size() == 1);
    CHECK(emits[2].rhs[0] == "z");
}

TEST_CASE("collectReferencedSignals: parameter references must NOT count as fanin",
          "[cdc][ast_utils][param]") {
    // Parameters are compile-time constants, not runtime signals, so
    // they must not appear in the fanin signal list. The OpenTitan
    // prim_flop pattern `q_o <= ResetValue` was inflating fanin.size()
    // to 2 (incorrectly counting `ResetValue` as a runtime fanin),
    // which broke the relaxed findNextFF (which requires fanin.size()
    // <= 1) and silently disabled 2-FF sync detection for every
    // OpenTitan-style synchronizer that parameterizes the reset.
    auto emits = collectEmissions(R"(
        module pflop #(parameter logic ResetValue = 1'b0)
            (input logic clk, rstn, d_i, output logic q_o);
            always_ff @(posedge clk or negedge rstn)
                if (!rstn) q_o <= ResetValue;  // parameter, not signal
                else       q_o <= d_i;
        endmodule
    )", "param_reset");
    // Two emissions: one for the reset branch (q_o), one for the
    // data branch (q_o). Each must show fanin = ["d_i"] only --
    // ResetValue (parameter) must NOT appear.
    REQUIRE(emits.size() >= 1);
    for (const auto& e : emits) {
        for (const auto& s : e.rhs) {
            CHECK(s != "ResetValue");
        }
    }
    // At least one emission should show the data-path fanin "d_i".
    bool found_d_i = false;
    for (const auto& e : emits)
        for (const auto& s : e.rhs)
            if (s == "d_i") found_d_i = true;
    CHECK(found_d_i);
}

TEST_CASE("splitAssignmentByLHS: range-select LHS resolves to base register",
          "[cdc][ast_utils][split][bitsel]") {
    // {a, b[1:0]} <= {c, d} — b[1:0] is a RangeSelect, similar to
    // ElementSelect. Should emit (b, [d]) for the range-select
    // slice as well.
    auto emits = collectEmissions(R"(
        module rsel (input logic clk, input logic c, input logic [1:0] d);
            logic a;
            logic [3:0] b;
            always_ff @(posedge clk) {a, b[1:0]} <= {c, d};
        endmodule
    )", "split_rsel");
    REQUIRE(emits.size() == 2);
    CHECK(emits[0].lhs == "a");
    CHECK(emits[1].lhs == "b");
}

TEST_CASE("splitAssignmentTargets: a copy is a target fed by one unchanged signal at the same bits",
          "[cdc][ast_utils][split][plain]") {
    // Synchronizer stage counting relies on this: logic, a dynamic index, a
    // broadcast RHS, or bits that move or change width are not one more
    // pass-through stage. Bits copied from the same positions of an equally
    // wide value are (a stage written bit by bit).
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module plain_copy (input logic clk, d, e, input logic [1:0] i, input logic [3:0] v, w,
                           input logic [0:1] u, input logic [1:0][1:0] n);
            logic q1, q2, q3, q4, q5, q6, q8, q9;
            logic [3:0] q7, p, p2;
            logic [1:0] r;
            logic [1:0][1:0] m;
            always_ff @(posedge clk) begin
                q1 <= d;
                q2 <= ~d;
                q3 <= v[2];
                q4 <= v[i];
                {q5, q6} <= {d, e};
                q7[0] <= d;
                {q8, q9} <= v[1:0];
                p[1] <= w[1];
                p[3:2] <= w[3:2];
                p[0] <= w[1];
                p[i] <= w[i];
                {p2[1], p2[0]} <= {w[1], w[0]};
                r[0] <= u[0];
                m[1][0] <= n[1][0];
                m[0] <= n[1];
            end
        endmodule
    )",
                                                    "split_plain");
    REQUIRE(compiled);
    std::vector<std::pair<std::string, bool>> targets;
    std::vector<std::optional<sv_cdccheck::BitSpan>> spans;
    for (const auto* assign : alwaysAssignments(compiled)) {
        sv_cdccheck::splitAssignmentTargets(*assign, [&](std::string lhs, std::vector<std::string>,
                                                         const slang::ast::Expression& target,
                                                         const slang::ast::Expression* rhs) {
            targets.emplace_back(std::move(lhs), rhs && sv_cdccheck::copiesUnchanged(target, *rhs));
            spans.push_back(sv_cdccheck::constantBitSpan(target));
        });
    }
    CHECK(targets == std::vector<std::pair<std::string, bool>>{{"q1", true},
                                                               {"q2", false},
                                                               {"q3", true},
                                                               {"q4", false},
                                                               {"q5", true},
                                                               {"q6", true},
                                                               {"q7", false},
                                                               {"q8", false},
                                                               {"q9", false},
                                                               {"p", true},
                                                               {"p", true},
                                                               {"p", false},
                                                               {"p", false},
                                                               {"p2", true},
                                                               {"p2", true},
                                                               {"r", false},
                                                               {"m", true},
                                                               {"m", false}});
    // Spans count from the LSB of the whole variable: u[0] of [0:1] is its
    // MSB, m[1][0] of [1:0][1:0] is bit 2, and a dynamic index has none.
    using sv_cdccheck::BitSpan;
    REQUIRE(spans.size() == targets.size());
    CHECK(spans[0] == BitSpan{0, 1, 1});
    CHECK(spans[5] == BitSpan{0, 1, 1});
    CHECK(spans[6] == BitSpan{0, 1, 4});
    CHECK(spans[10] == BitSpan{2, 2, 4});
    CHECK_FALSE(spans[12].has_value());
    CHECK(spans[13] == BitSpan{1, 1, 4});
    CHECK(spans[15] == BitSpan{0, 1, 2});
    CHECK(spans[16] == BitSpan{2, 1, 4});
    CHECK(spans[17] == BitSpan{0, 2, 4});
}

TEST_CASE("taskRegisterWrites: a function argument must be evaluated once before the write",
          "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    const char* source = R"(
        module dut(input logic clk, d, output logic q);
            logic state;
            function automatic logic step(input logic x);
                state = x;
                return x;
            endfunction
            task automatic once(input logic a); q <= a ^ 1'b1; endtask
            task automatic twice(input logic a); q <= a | a; endtask
            task automatic skip(input logic a); q <= 1'b1 || a; endtask
            task automatic unused(input logic a); q <= 1'b0; endtask
            task automatic guarded(input logic a); if (d) q <= a; endtask
            task automatic fanout(input logic a);
                logic t;
                t = a;
                q <= t;
                state <= t;
            endtask
            always @(posedge clk) once(step(d));
            always @(posedge clk) twice(step(d));
            always @(posedge clk) skip(step(d));
            always @(posedge clk) unused(step(d));
            always @(posedge clk) guarded($unsigned(step(d)));
            always @(posedge clk) fanout(step(d));
            always @(posedge clk) twice(d ? step(d) : d);
        endmodule
    )";
    auto compiled = testutils::cdc::compileInlineSV(source, "task_once");
    REQUIRE(compiled);
    size_t checked = 0;
    for (const auto* top : compiled.compilation->getRoot().topInstances) {
        for (const auto& block : top->body.membersOfType<ProceduralBlockSymbol>()) {
            const auto& stmt = block.getBody().as<TimedStatement>().stmt;
            const auto& call = stmt.as<ExpressionStatement>().expr.as<CallExpression>();
            CAPTURE(call.getSubroutineName());
            const auto* body = sv_cdccheck::taskRegisterWrites(call);
            if (call.arguments()[0]->kind == ExpressionKind::ConditionalOp) {
                CHECK_FALSE(body);
                ++checked;
                continue;
            }
            REQUIRE(body);
            std::vector<const AssignmentExpression*> writes;
            collectAssignmentExprs(*body, writes);
            REQUIRE(writes.size() == (call.getSubroutineName() == "fanout" ? 3 : 2));
            const auto* commit = writes.back();
            CHECK_FALSE(commit->isNonBlocking());
            CHECK(sv_cdccheck::extractSignalName(commit->left()) == "state");
            CHECK(sv_cdccheck::extractSignalName(commit->right()) == "d");
            for (const auto* write : writes)
                if (write != commit)
                    CHECK(write->isNonBlocking());
            // The task can use the result zero or many times. No reference
            // may evaluate step a second time, even after short circuiting.
            size_t calls = 0;
            body->visit(makeVisitor([&](auto&, const CallExpression&) { ++calls; }));
            CHECK(calls == 0);
            CHECK_FALSE(sv_cdccheck::taskRegisterCopy(call));
            ++checked;
        }
    }
    CHECK(checked == 7);
}

TEST_CASE("taskRegisterWrites: local copies bind each call in statement order", "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    const char* source = R"(
        module dut(input logic clk, d, aux, output logic q, r);
            task automatic load(input logic a, b);
                logic d;
                d = a;
                q <= d;
                d = b;
                r <= d;
            endtask
            task automatic conditional(input logic a);
                logic t;
                if (aux) t = a;
                q <= t;
            endtask
            task automatic old(input logic a);
                logic t;
                q <= t;
                t = a;
            endtask
            task automatic persistent(input logic a);
                static logic t;
                q <= t;
                t = a;
            endtask
            always @(posedge clk) load(d, aux);
            always @(posedge clk) load(aux, d);
            always @(posedge clk) conditional(d);
            always @(posedge clk) old(d);
            always @(posedge clk) persistent(d);
        endmodule
    )";
    auto compiled = testutils::cdc::compileInlineSV(source, "task_locals");
    REQUIRE(compiled);
    size_t checked = 0;
    for (const auto* top : compiled.compilation->getRoot().topInstances) {
        for (const auto& block : top->body.membersOfType<ProceduralBlockSymbol>()) {
            const auto& stmt = block.getBody().as<TimedStatement>().stmt;
            const auto& call = stmt.as<ExpressionStatement>().expr.as<CallExpression>();
            CAPTURE(call.getSubroutineName());
            const auto* body = sv_cdccheck::taskRegisterWrites(call);
            if (call.getSubroutineName() == "load") {
                REQUIRE(body);
                const auto writes = body->as<StatementList>().list;
                REQUIRE(writes.size() == 2);
                for (size_t i = 0; i < writes.size(); ++i) {
                    const auto& write = writes[i]->as<ExpressionStatement>().expr.as<AssignmentExpression>();
                    CHECK(write.isNonBlocking());
                    CHECK(&write.right() == call.arguments()[i]);
                }
            }
            else {
                CHECK_FALSE(body);
            }
            ++checked;
        }
    }
    CHECK(checked == 5);
}

TEST_CASE("taskRegisterWrites: shared slices keep call order and the untouched bits", "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module dut(input logic clk, output logic [1:0] mirror);
            logic guard;
            logic [1:0] sel;
            task automatic update(input logic c);
                if (c) sel[1] = 1'b0;
                mirror <= sel;
                sel[0] = c;
            endtask
            always @(posedge clk) update(guard);
        endmodule
    )",
                                                    "task_shared_slice");
    REQUIRE(compiled);
    const auto& top = compiled.compilation->getRoot().topInstances.front()->body;
    const auto& block = *top.membersOfType<ProceduralBlockSymbol>().begin();
    const auto& call = block.getBody().as<TimedStatement>().stmt.as<ExpressionStatement>().expr;
    const auto* body = sv_cdccheck::taskRegisterWrites(call);
    REQUIRE(body);
    std::vector<const AssignmentExpression*> writes;
    collectAssignmentExprs(*body, writes);
    REQUIRE(writes.size() == 2);
    REQUIRE(writes[0]->isNonBlocking());
    REQUIRE_FALSE(writes[1]->isNonBlocking());
    const std::string states = "01xz";
    for (char c : states)
        for (char high : states)
            for (char low : states) {
                CAPTURE(c, high, low);
                EvalContext eval(ASTContext(top, LookupLocation::max), EvalFlags::IsScript);
                eval.pushEmptyFrame();
                eval.createLocal(&top.find("guard")->as<ValueSymbol>(),
                                 slang::SVInt::fromString(std::string("1'b") + c));
                eval.createLocal(&top.find("sel")->as<ValueSymbol>(),
                                 slang::SVInt::fromString(std::string("2'b") + high + low));
                for (const auto* write : writes) {
                    auto value = write->right().eval(eval);
                    REQUIRE(value.isInteger());
                    const auto bits = std::string("2'b") + (c == '1' ? '0' : high) + (write->isNonBlocking() ? low : c);
                    CHECK(exactlyEqual(value.integer(), slang::SVInt::fromString(bits)));
                }
            }
}

TEST_CASE("taskRegisterWrites: automatic output defaults differ from inout history", "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module dut(input logic clk, p, t, output logic a, b, output bit c);
            task automatic update(input logic cond, x, output logic o, inout logic io, output bit z);
                if (cond) begin o = x; io = x; z = 1; end
            endtask
            always @(posedge clk) update(p, t, a, b, c);
            always @(posedge clk) update(p, t, a, a, c);
        endmodule
    )",
                                                    "task_copy_history");
    REQUIRE(compiled);
    const auto& top = compiled.compilation->getRoot().topInstances.front()->body;
    const auto blocks = top.membersOfType<ProceduralBlockSymbol>();
    size_t index = 0;
    for (const auto& block : blocks) {
        const auto& call = block.getBody().as<TimedStatement>().stmt.as<ExpressionStatement>().expr;
        const auto* body = sv_cdccheck::taskRegisterWrites(call);
        if (index++) {
            CHECK_FALSE(body);
            continue;
        }
        REQUIRE(body);
        std::vector<const AssignmentExpression*> writes;
        collectAssignmentExprs(*body, writes);
        REQUIRE(writes.size() == 1);
        const std::string states = "01xz";
        for (char cond : states)
            for (char data : states)
                for (char old : states) {
                    CAPTURE(cond, data, old);
                    EvalContext eval(ASTContext(top, LookupLocation::max), EvalFlags::IsScript);
                    eval.pushEmptyFrame();
                    auto init = [&](const char* name, char bit) {
                        eval.createLocal(&top.find(name)->as<ValueSymbol>(),
                                         slang::SVInt::fromString(std::string("1'b") + bit));
                    };
                    init("p", cond);
                    init("t", data);
                    init("a", '1');
                    init("b", old);
                    init("c", '1');
                    auto value = writes.front()->right().eval(eval);
                    REQUIRE(value.isInteger());
                    const auto bits =
                        cond == '1' ? std::string("3'b") + data + data + "1" : std::string("3'bx") + old + "0";
                    CHECK(exactlyEqual(value.integer(), slang::SVInt::fromString(bits)));
                }
    }
    CHECK(index == 2);
}

TEST_CASE("taskRegisterWrites: each blocking arm uses the four-state entry guard", "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module dut(input logic clk, input logic [1:0] select, output logic [1:0] q);
            task automatic capture(input logic [1:0] c);
                logic a, b;
                if (c) begin
                    a = 1;
                    b = ~a;
                end else begin
                    b = 1;
                    a = ~b;
                end
                q <= {a, b};
            endtask
            always @(posedge clk) capture(select);
        endmodule
    )",
                                                    "task_arm_order");
    REQUIRE(compiled);
    const auto& top = compiled.compilation->getRoot().topInstances.front()->body;
    const auto& block = *top.membersOfType<ProceduralBlockSymbol>().begin();
    const auto& call = block.getBody().as<TimedStatement>().stmt.as<ExpressionStatement>().expr;
    const auto* body = sv_cdccheck::taskRegisterWrites(call);
    REQUIRE(body);
    std::vector<const AssignmentExpression*> writes;
    collectAssignmentExprs(*body, writes);
    REQUIRE(writes.size() == 1);
    const std::string states = "01xz";
    for (char high : states)
        for (char low : states) {
            CAPTURE(high, low);
            EvalContext eval(ASTContext(top, LookupLocation::max), EvalFlags::IsScript);
            eval.pushEmptyFrame();
            eval.createLocal(&top.find("select")->as<ValueSymbol>(),
                             slang::SVInt::fromString(std::string("2'b") + high + low));
            auto value = writes.front()->right().eval(eval);
            REQUIRE(value.isInteger());
            const auto expected = high == '1' || low == '1' ? "2'b10" : "2'b01";
            CHECK(exactlyEqual(value.integer(), slang::SVInt::fromString(expected)));
        }
}

TEST_CASE("taskRegisterWrites: equal offsets in two words preserve entry operands", "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module dut(input logic clk, output logic [3:0] mirror);
            logic [0:1] a;
            logic [1:0] b;
            task automatic update;
                if (a[1]) a[1] = b[1];
                else b[0] = a[1];
                mirror <= {a, b};
            endtask
            always @(posedge clk) update();
        endmodule
    )",
                                                    "task_two_words");
    REQUIRE(compiled);
    const auto& top = compiled.compilation->getRoot().topInstances.front()->body;
    const auto& block = *top.membersOfType<ProceduralBlockSymbol>().begin();
    const auto& call = block.getBody().as<TimedStatement>().stmt.as<ExpressionStatement>().expr;
    const auto* body = sv_cdccheck::taskRegisterWrites(call);
    REQUIRE(body);
    std::vector<const AssignmentExpression*> writes;
    collectAssignmentExprs(*body, writes);
    REQUIRE(writes.size() == 2);
    const std::string states = "01xz";
    for (char guard : states)
        for (char hi : states)
            for (char lo : states) {
                CAPTURE(guard, hi, lo);
                EvalContext eval(ASTContext(top, LookupLocation::max), EvalFlags::IsScript);
                eval.pushEmptyFrame();
                eval.createLocal(&top.find("a")->as<ValueSymbol>(),
                                 slang::SVInt::fromString(std::string("2'b1") + guard));
                eval.createLocal(&top.find("b")->as<ValueSymbol>(),
                                 slang::SVInt::fromString(std::string("2'b") + hi + lo));
                const auto bits = std::string("4'b1") + (guard == '1' ? hi : guard) + hi + (guard == '1' ? lo : guard);
                for (const auto* write : writes) {
                    auto value = write->right().eval(eval);
                    REQUIRE(value.isInteger());
                    CHECK(exactlyEqual(value.integer(), slang::SVInt::fromString(bits)));
                }
            }
}

TEST_CASE("taskRegisterWrites: both selected arms read the old guard before a partial write",
          "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module dut(input logic clk, output logic [0:2] mirror);
            logic [0:2] sel;
            task automatic update;
                if (sel[0]) sel[0] = sel[2];
                else sel[2] = 1'b1;
                mirror <= sel;
            endtask
            always @(posedge clk) update();
        endmodule
    )",
                                                    "task_two_arms");
    REQUIRE(compiled);
    const auto& top = compiled.compilation->getRoot().topInstances.front()->body;
    const auto& block = *top.membersOfType<ProceduralBlockSymbol>().begin();
    const auto& call = block.getBody().as<TimedStatement>().stmt.as<ExpressionStatement>().expr;
    const auto* body = sv_cdccheck::taskRegisterWrites(call);
    REQUIRE(body);
    std::vector<const AssignmentExpression*> writes;
    collectAssignmentExprs(*body, writes);
    REQUIRE(writes.size() == 2);
    const std::string states = "01xz";
    for (char guard : states)
        for (char gap : states)
            for (char low : states) {
                CAPTURE(guard, gap, low);
                EvalContext eval(ASTContext(top, LookupLocation::max), EvalFlags::IsScript);
                eval.pushEmptyFrame();
                eval.createLocal(&top.find("sel")->as<ValueSymbol>(),
                                 slang::SVInt::fromString(std::string("3'b") + guard + gap + low));
                const auto bits = std::string("3'b") + (guard == '1' ? low : guard) + gap + (guard == '1' ? low : '1');
                for (const auto* write : writes) {
                    auto value = write->right().eval(eval);
                    REQUIRE(value.isInteger());
                    CHECK(exactlyEqual(value.integer(), slang::SVInt::fromString(bits)));
                }
            }
}

TEST_CASE("taskRegisterWrites: local updates preserve procedural X and Z selection", "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module dut(input logic clk, output logic a, b, c, d);
            logic data;
            logic [1:0] select;
            task automatic sample(input logic x, input logic [1:0] s);
                logic v;
                v = x;
                a <= v;
                if (s) v = 1'b0;
                b <= v;
                if (s[0]) v = x; else v = 1'b0;
                c <= v;
                case (s[0]) 1'b1: v = x; default: v = 1'b0; endcase
                d <= v;
            endtask
            always @(posedge clk) sample(data, select);
        endmodule
    )",
                                                    "task_choice");
    REQUIRE(compiled);
    const auto& top = compiled.compilation->getRoot().topInstances.front()->body;
    const auto& block = *top.membersOfType<ProceduralBlockSymbol>().begin();
    const auto& call = block.getBody().as<TimedStatement>().stmt.as<ExpressionStatement>().expr;
    const auto* body = sv_cdccheck::taskRegisterWrites(call);
    REQUIRE(body);
    std::vector<const AssignmentExpression*> writes;
    collectAssignmentExprs(*body, writes);
    REQUIRE(writes.size() == 4);
    const std::string states = "01xz";
    for (char high : states)
        for (char low : states)
            for (char data : states) {
                CAPTURE(high, low, data);
                EvalContext eval(ASTContext(top, LookupLocation::max), EvalFlags::IsScript);
                eval.pushEmptyFrame();
                eval.createLocal(&top.find("data")->as<ValueSymbol>(),
                                 slang::SVInt::fromString(std::string("1'b") + data));
                eval.createLocal(&top.find("select")->as<ValueSymbol>(),
                                 slang::SVInt::fromString(std::string("2'b") + high + low));
                const char expected[] = {data, high == '1' || low == '1' ? '0' : data, low == '1' ? data : '0',
                                         low == '1' ? data : '0'};
                for (size_t i = 0; i < writes.size(); ++i) {
                    CAPTURE(i);
                    auto value = writes[i]->right().eval(eval);
                    REQUIRE(value.isInteger());
                    CHECK(exactlyEqual(value.integer(), slang::SVInt::fromString(std::string("1'b") + expected[i])));
                }
            }
}

TEST_CASE("taskRegisterWrites: nested tasks share limits and keep effects at the outer call site",
          "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    std::string source = R"(
        module dut(input logic clk, d, aux, output logic q);
            logic state;
            function automatic logic step(input logic x);
                state = x;
                return x;
            endfunction
            task automatic hop0(input logic x); q <= x; endtask
            task automatic swapped(input logic a, b);
                logic tmp;
                tmp = b;
                hop0(tmp);
            endtask
            task automatic recurse(input logic a); recurse(a); endtask
            task automatic first(input logic a); second(a); endtask
            task automatic second(input logic a); first(a); endtask
            task automatic inner_effect(input logic a); hop0(step(a)); endtask
            task automatic outer_effect(input logic a); hop0(a); endtask
            task automatic get(input logic a, output logic y); y = a; endtask
            task automatic with_output(input logic a);
                logic tmp;
                get(a, tmp);
                q <= tmp;
            endtask
    )";
    for (int i = 1; i <= 8; ++i)
        source += "task automatic hop" + std::to_string(i) + "(input logic x); hop" + std::to_string(i - 1) +
                  "(x); endtask\n";
    // Each substitution duplicates the input four times and adds two levels.
    for (int i = 1; i <= 5; ++i) {
        const std::string previous = i == 1 ? "hop0" : "fold" + std::to_string(i - 1);
        source += "task automatic fold" + std::to_string(i) + "(input logic x); " + previous +
                  "((x ^ x) | (x ^ x)); endtask\n";
    }
    // A list plus the call, child assignment and rebound assignment for each invocation.
    for (int n : {42, 43}) {
        source += "task automatic many" + std::to_string(n) + "(input logic x);\n";
        for (int i = 0; i < n; ++i)
            source += "hop0(x);\n";
        source += "endtask\n";
    }
    source += R"(
            always @(posedge clk) swapped(d, aux);
            always @(posedge clk) swapped(aux, d);
            always @(posedge clk) recurse(d);
            always @(posedge clk) first(d);
            always @(posedge clk) inner_effect(d);
            always @(posedge clk) outer_effect(step(d));
            always @(posedge clk) with_output(d);
            always @(posedge clk) hop8(d);
            always @(posedge clk) hop7(d);
            always @(posedge clk) fold5(d);
            always @(posedge clk) fold4(d);
            always @(posedge clk) many43(d);
            always @(posedge clk) many42(d);
        endmodule
    )";
    auto compiled = testutils::cdc::compileInlineSV(source, "task_nested");
    REQUIRE(compiled);
    sv_cdccheck::SubroutineReadsCache cache;
    size_t checked = 0;
    for (const auto* top : compiled.compilation->getRoot().topInstances) {
        for (const auto& block : top->body.membersOfType<ProceduralBlockSymbol>()) {
            const auto& stmt = block.getBody().as<TimedStatement>().stmt;
            const auto& call = stmt.as<ExpressionStatement>().expr.as<CallExpression>();
            const auto name = call.getSubroutineName();
            CAPTURE(name);
            const auto* body = sv_cdccheck::taskRegisterWrites(call);
            CHECK(body == sv_cdccheck::taskRegisterWrites(call));
            if (name == "outer_effect") {
                REQUIRE(body);
                std::vector<const AssignmentExpression*> writes;
                collectAssignmentExprs(*body, writes);
                REQUIRE(writes.size() == 2);
                CHECK(writes[0]->isNonBlocking());
                CHECK_FALSE(writes[1]->isNonBlocking());
                CHECK(sv_cdccheck::extractSignalName(writes[0]->left()) == "q");
                CHECK(sv_cdccheck::extractSignalName(writes[1]->left()) == "state");
                CHECK(&writes[0]->right() == &writes[1]->right());
            } else if (name == "fold4") {
                CHECK(body);
            } else if (name == "hop7" || name == "hop8" || name == "many42" || name == "swapped") {
                REQUIRE(body);
                std::vector<const AssignmentExpression*> writes;
                collectAssignmentExprs(*body, writes);
                REQUIRE(writes.size() == (name == "many42" ? 42 : 1));
                for (const auto* write : writes)
                    CHECK(&write->right() == call.arguments()[name == "swapped" ? 1 : 0]);
            } else {
                CHECK_FALSE(body);
            }
            ++checked;
        }
    }
    CHECK(checked == 13);
}

TEST_CASE("splitCallOutputs: only an unaliased, unchanged nested copy can bypass a task call",
          "[cdc][ast_utils][subroutine]") {
    using namespace slang::ast;
    const char* source = R"(
        module dut(input logic clk, d, aux, output logic q);
            logic state;
            function automatic logic step(input logic x);
                state = x;
                return x;
            endfunction
            task automatic copy(input logic x, output logic y); y = x; endtask
            task automatic relay(input logic a, b, output logic z); copy(a, z); endtask
            task automatic effect(input logic a, output logic z); copy(step(a), z); endtask
            task automatic write_both(input logic x, output logic y); state = x; y = x; endtask
            task automatic extra(input logic a, output logic z); write_both(a, z); endtask
            task automatic guarded(input logic x, output logic y); if (aux) y = x; endtask
            task automatic conditional(input logic a, output logic z); guarded(a, z); endtask
            task automatic cast(input bit x, output logic y); y = x; endtask
            task automatic converted(input logic a, output logic z); cast(a, z); endtask
            task automatic in_place(input logic a, output logic z); copy(z, z); endtask
            task static saved(input logic x, output logic y); y = x; endtask
            task automatic persistent(input logic a, output logic z); saved(a, z); endtask

            always @(posedge clk) relay(d, aux, q);
            always @(posedge clk) relay(d, step(aux), q);
            always @(posedge clk) relay(d, q, q);
            always @(posedge clk) relay(q, aux, q);
            always @(posedge clk) effect(d, q);
            always @(posedge clk) extra(d, q);
            always @(posedge clk) conditional(d, q);
            always @(posedge clk) converted(d, q);
            always @(posedge clk) in_place(d, q);
            always @(posedge clk) persistent(d, q);
            always @(posedge clk) relay(.z(q), .b(d), .a(aux));
        endmodule
    )";
    auto compiled = testutils::cdc::compileInlineSV(source, "task_nested_output");
    REQUIRE(compiled);
    sv_cdccheck::SubroutineReadsCache cache;
    size_t checked = 0;
    for (const auto* top : compiled.compilation->getRoot().topInstances) {
        for (const auto& block : top->body.membersOfType<ProceduralBlockSymbol>()) {
            const auto& stmt = block.getBody().as<TimedStatement>().stmt;
            const auto& call = stmt.as<ExpressionStatement>().expr.as<CallExpression>();
            CAPTURE(checked, call.getSubroutineName());
            // A safe call before and after the unsafe calls exercises the shared cache.
            const Expression* expected = checked == 0 || checked == 10 ? call.arguments()[0] : &call;
            size_t outputs = 0;
            sv_cdccheck::splitCallOutputs(
                call, [&](const auto&, auto, auto, const auto&, const Expression& value, auto guards) {
                    CHECK(&value == expected);
                    CHECK(guards.empty());
                    ++outputs;
                });
            CHECK(outputs == 1);
            ++checked;
        }
    }
    CHECK(checked == 11);
}

TEST_CASE("subroutineReads: one read per signal bits, and indices fixed by constant arguments",
          "[cdc][ast_utils][subroutine]") {
    const char* source = R"(
        module sr(input logic clk, input logic [3:0] d, input int sel, output logic q, r, s, t);
            logic [3:0] k;
            always_ff @(posedge clk) k <= d;
            function automatic logic many(); return k[1] ^ k[1] ^ k[1] ^ k[2]; endfunction
            function automatic logic pick(input int i); return k[i]; endfunction
            function automatic logic pass(input int i); return pick(i + 1); endfunction
            always_ff @(posedge clk) q <= many();
            always_ff @(posedge clk) r <= pick(3);
            always_ff @(posedge clk) s <= pass(1);
            always_ff @(posedge clk) t <= pick(sel);
        endmodule
    )";
    auto compiled = testutils::cdc::compileInlineSV(source, "subroutine_reads");
    REQUIRE(compiled);
    std::vector<const slang::ast::CallExpression*> calls;
    for (const auto* assign : alwaysAssignments(compiled))
        if (const auto* call = assign->right().unwrapImplicitConversions().as_if<slang::ast::CallExpression>())
            calls.push_back(call);
    REQUIRE(calls.size() == 4);
    const sv_cdccheck::SubroutineReadsCache cache;
    for (int pass = 0; pass < 2; ++pass) {
        // k[1] read three times is one read.
        CHECK(sv_cdccheck::subroutineReads(*calls[0]).size() == 2);
        for (const auto [call, bit] : {std::pair{calls[1], 3}, std::pair{calls[2], 2}}) {
            const auto reads = sv_cdccheck::subroutineReads(*call);
            REQUIRE(reads.size() == 1);
            REQUIRE(reads[0].fixed.size() == 1);
            CHECK(reads[0].fixed[0].second == bit);
        }
        // A run-time argument fixes nothing: the whole of k is read.
        const auto whole = sv_cdccheck::subroutineReads(*calls[3]);
        REQUIRE(whole.size() == 1);
        CHECK(whole[0].fixed.empty());
        CHECK(whole[0].expr->kind == slang::ast::ExpressionKind::NamedValue);
    }
}
