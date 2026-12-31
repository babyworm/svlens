// BitModel against slang: the same design is evaluated by the bit graph and by
// slang's own constant evaluator, for random values of the inputs.

#include "TestHelpersCdc.h"
#include "cdc/bdd.h"
#include "cdc/bit_model.h"
#include "cdc/gray_proof.h"
#include "cdc/hold_search.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <slang/ast/ASTVisitor.h>
#include <slang/ast/Compilation.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <sstream>

using namespace slang::ast;
using namespace sv_cdccheck;
using namespace std::string_view_literals;
using testutils::cdc::compileInlineSV;

namespace {

constexpr char Unknown = 2;
using Assignment = std::map<std::pair<const ValueSymbol*, uint32_t>, bool>;

// The value of every node; operands always come before the nodes that use them.
std::vector<char> valuesOf(const BitGraph& g, const Assignment& leaves) {
    std::vector<char> out(g.size(), Unknown);
    auto get = [&](Bit x) { return out[x >> 1] == Unknown ? Unknown : char(out[x >> 1] ^ char(x & 1)); };
    for (Bit x = 0; x < g.size() * 2; x += 2) {
        const auto& n = g.node(x);
        auto& v = out[x >> 1];
        const char a = BitGraph::isLeaf(n) ? 0 : get(n.a), b = get(n.b), c = get(n.c);
        switch (n.kind) {
        case BitGraph::Kind::Constant:
            v = 0;
            break;
        case BitGraph::Kind::And:
            v = a == 0 || b == 0 ? 0 : a == Unknown || b == Unknown ? Unknown : 1;
            break;
        case BitGraph::Kind::Xor:
            v = a == Unknown || b == Unknown ? Unknown : char(a ^ b);
            break;
        case BitGraph::Kind::Mux:
            v = a == Unknown ? (b == c ? b : Unknown) : a ? b : c;
            break;
        default:
            if (const auto it = leaves.find({g.leafOf(x).symbol, g.leafOf(x).bit}); it != leaves.end())
                v = it->second;
        }
    }
    return out;
}

struct Design {
    testutils::cdc::InlineCompileResult result;
    const InstanceBodySymbol* top;

    explicit Design(const std::string& code) : result(compileInlineSV(code, "bit_model")) {
        INFO(code);
        REQUIRE(result);
        top = &result.compilation->getRoot().topInstances[0]->body;
    }
    const ValueSymbol& operator[](std::string_view name) const {
        const auto* symbol = top->find(name);
        INFO(name);
        REQUIRE(symbol);
        return symbol->kind == SymbolKind::Port ? symbol->as<PortSymbol>().internalSymbol->as<ValueSymbol>()
                                                : symbol->as<ValueSymbol>();
    }
};

slang::SVInt bitsOf(const slang::ConstantValue& value) {
    return value.isInteger() ? value.integer() : value.convertToInt().integer();
}

// Runs every assignment and combinational block of the top module in source
// order with slang, and compares each variable with the graph. Returns how many
// bits both sides knew.
size_t compare(const std::string& code, unsigned seed, int rounds) {
    const Design design(code);
    BitModel model(*design.result.compilation);
    std::vector<std::pair<const VariableSymbol*, Word>> variables;
    std::vector<const ValueSymbol*> inputs;
    for (const auto* port : design.top->getPortList())
        inputs.push_back(&port->as<PortSymbol>().internalSymbol->as<ValueSymbol>());
    for (const auto& variable : design.top->membersOfType<VariableSymbol>())
        if (std::ranges::find(inputs, &variable) == inputs.end() && variable.getType().isIntegral()) {
            variables.emplace_back(&variable, model.value(variable));
            REQUIRE(variables.back().second.size() == variable.getType().getBitWidth());
        }

    std::mt19937 random(seed);
    size_t known = 0;
    for (int round = 0; round < rounds; ++round) {
        Assignment leaves;
        EvalContext eval(ASTContext(*design.top, LookupLocation::max), EvalFlags::IsScript);
        eval.pushEmptyFrame();
        for (const auto* input : inputs) {
            std::string digits;
            const auto width = input->getType().getBitWidth();
            for (uint32_t i = width; i-- > 0;) {
                const bool bit = random() & 1;
                leaves[{input, i}] = bit;
                digits += bit ? '1' : '0';
            }
            auto value = slang::SVInt::fromString(std::to_string(width) + "'b" + digits);
            value.setSigned(input->getType().isSigned());
            eval.createLocal(input, value);
        }
        for (const auto& variable : design.top->membersOfType<VariableSymbol>())
            if (!eval.findLocal(&variable))
                eval.createLocal(&variable, variable.getType().getDefaultValue());
        for (const auto& member : design.top->members()) {
            if (const auto* assign = member.as_if<ContinuousAssignSymbol>())
                assign->getAssignment().eval(eval);
            else if (const auto* block = member.as_if<ProceduralBlockSymbol>())
                block->getBody().eval(eval);
        }
        const auto values = valuesOf(model.graph, leaves);
        for (const auto& [variable, word] : variables) {
            const auto expected = bitsOf(*eval.findLocal(variable));
            for (int32_t i = 0; i < int32_t(word.size()); ++i) {
                if (expected[i].isUnknown())
                    continue;
                const char bit = values[word[size_t(i)] >> 1];
                CAPTURE(code, round, variable->name, i, expected.toString());
                REQUIRE(bit != Unknown);
                REQUIRE(int(bit ^ char(word[size_t(i)] & 1)) == int(expected[i].value));
                ++known;
            }
        }
    }
    return known;
}

const std::string ports = R"(
    typedef enum logic [1:0] {IDLE, BUSY = 2'd2, DONE} state_t;
    typedef struct packed { logic [2:0] hi; logic signed [3:0] lo; logic v; } pair_t;
    typedef struct { logic [2:0] first; logic [4:0] second; } loose_t;
    module top (input logic [7:0] a, b, input logic signed [5:0] s, t, input logic [2:0] i,
                input logic [0:6] r, input logic [3:0][2:0] w, input logic [2:5][1:0] v,
                input pair_t p, input state_t e);
    localparam logic [7:0] K = 8'hA6;
)";

// A random expression over the ports above. No select leaves its operand: slang
// would give x, which `===` and `inside` turn into a definite answer.
struct Generator {
    std::mt19937 random;
    unsigned pick(unsigned n) { return random() % n; }
    static std::vector<std::string> split(const std::string& list) {
        std::istringstream in(list);
        return {std::istream_iterator<std::string>(in), {}};
    }
    std::string leaf() {
        static const auto leaves = split("a b s t i r w v p e K a[i] a[i[1:0]+:3] b[i[1:0]+3-:2] r[i[1:0]+:2] "
                                         "r[i[2:1]+2-:3] a[6:2] r[1:4] w[i[2:1]] w[2:1] v[3] v[3:4] w[i[1:0]][1] "
                                         "p.hi p.lo p.lo[i[1:0]] p[5:1] 4'd9 5'sd11 -3'sd2 3 -7 '1 1'b0 BUSY "
                                         "v[i[1:0]+3'd2] s[3-:2]");
        return leaves[pick(unsigned(leaves.size()))];
    }
    std::string make(int depth) {
        if (depth == 0)
            return leaf();
        static const auto unary = split("~ - + ! & | ^ ~& ~| ~^");
        static const auto binary = split("+ - * & | ^ ~^ == != < <= > >= && || << >> <<< >>> === !== -> <->");
        const auto x = [&] { return make(depth - 1); };
        const auto wrap = [](const std::string& text) { return "(" + text + ")"; };
        switch (pick(12)) {
        case 0:
        case 1:
            return wrap(unary[pick(unsigned(unary.size()))] + wrap(x()));
        case 2:
            return wrap(x() + " ? " + x() + " : " + x());
        case 3:
            return "{" + wrap(x()) + ", " + wrap(x()) + "}";
        case 4:
            return "{" + std::to_string(1 + pick(3)) + "{" + wrap(x()) + "}}";
        case 5:
            return (pick(2) ? "$signed(" : "$unsigned(") + x() + ")";
        case 6:
            return std::to_string(1 + pick(12)) + "'(" + x() + ")";
        case 7:
            return wrap(wrap(x()) + (pick(2) ? " / " : " % ") + "8'd" + std::to_string(1u << pick(5)));
        case 8:
            return wrap(wrap(x()) + " inside {[3:9], " + leaf() + ", 8'b1?0?_1?01}");
        default:
            return wrap(x() + " " + binary[pick(unsigned(binary.size()))] + " " + x());
        }
    }
};

std::set<Bit> leavesOf(const BitGraph& g, Word word) {
    std::set<Bit> leaves, seen;
    while (!word.empty()) {
        const Bit x = word.back() & ~Bit(1);
        const auto& n = g.node(x);
        word.pop_back();
        if (!seen.insert(x).second)
            continue;
        if (BitGraph::isLeaf(n))
            leaves.insert(x);
        else if (n.kind != BitGraph::Kind::Constant)
            word.insert(word.end(), {n.a, n.b, n.c});
    }
    return leaves;
}

bool readsOpaque(const BitGraph& g, Word word) {
    return std::ranges::any_of(leavesOf(g, std::move(word)),
                               [&](Bit leaf) { return g.node(leaf).kind == BitGraph::Kind::Opaque; });
}

} // namespace

TEST_CASE("BDD: fixed selectors skip dead fanin without dropping the surviving quantifier", "[cdc][bdd]") {
    Effort effort{256, false};
    Bdd bdd(effort, 256);
    const auto s = bdd.variable(0), data = bdd.variable(1), a = bdd.variable(2), b = bdd.variable(3);
    const auto cone = bdd.differ(a, b);
    std::vector<std::vector<bool>> gone(4);
    gone[0] = {false, true};
    for (const auto pick : {False, True}) {
        effort.left = 256;
        const Fn root = pick ? bdd.ite(s, data, cone) : bdd.ite(s, cone, data);
        for (const Fn flip : {False, True}) {
            CAPTURE(pick, flip);
            // The selector and data are the only two live nodes.
            effort.left = 2;
            CHECK(bdd.compose(root ^ flip, {pick}) == (data ^ flip));
            for (const bool all : {false, true}) {
                effort.left = 3;
                CHECK(bdd.before(root ^ flip, {pick, data, a, b}, gone, all) == (all ? False : True));
            }
            effort.left = 2;
            CHECK_THROWS_AS(bdd.compose(root ^ flip, {None}), GiveUp);
            effort.left = 256;
            CHECK(bdd.compose(root ^ flip, {None}) == (root ^ flip));
        }
    }
}

TEST_CASE("BDD: a discarded replacement cannot exhaust the node table", "[cdc][bdd]") {
    Effort effort{256, false};
    Bdd bdd(effort, 7);
    const auto s = bdd.variable(0), data = bdd.variable(1), a = bdd.variable(2), b = bdd.variable(3);
    const auto root = bdd.ite(s, bdd.differ(a, b), data);
    REQUIRE(bdd.size() == 7);
    CHECK(bdd.compose(root, {False, None, data}) == data);
    CHECK(bdd.before(root, {False, data, data, b}, std::vector<std::vector<bool>>(4), false) == data);
    CHECK_THROWS_AS(bdd.compose(root, {True, None, data}), GiveUp);
}

TEST_CASE("Payload hold: shared fanin is counted once per group and stops at flop boundaries", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, d, input logic [127:0] flags, input logic [64:0] select);
            logic payload, delayed;
            logic [64:0] capture;
            always_ff @(posedge a) begin
                payload <= d;
                delayed <= payload;
            end
            always_ff @(posedge b) capture <= select & {65{delayed ^ (^flags)}};
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.capture = model.value(design["capture"]);
    REQUIRE(query.capture.size() == 65);

    // Enough for the first group, not the second. Never reuse a partial fanin as a proof.
    query.effort = 450;
    const auto stopped = searchHold(model, query, inputs).check;
    CHECK(stopped.status == HoldCheck::Status::Unproven);
    REQUIRE(stopped.step_limit);
    CHECK(std::string_view(stopped.step_limit->phase) == "connectivity");
    CHECK(stopped.step_limit->budget == 450);
    CHECK(stopped.step_limit->spent <= 450);
    CHECK(stopped.step_limit->spent + stopped.step_limit->requested > 450);
    // The two groups fit. Repeating the reduction for every bit would exceed this budget.
    query.effort = 800;
    const auto result = searchHold(model, query, inputs);
    CHECK(result.no_condition);
    CHECK_FALSE(result.check.step_limit);
    CHECK(result.check.status == HoldCheck::Status::Proven);
    CHECK(result.check.reason.starts_with("No bit of "));
    query.effort = 450;
    CHECK(searchHold(model, query, inputs).check.status == HoldCheck::Status::Unproven);
}

TEST_CASE("Payload hold: share a bounded retry among inconclusive rows", "[cdc][bit_model]") {
    constexpr size_t total = size_t(1) << 26;
    CHECK(holdRetryEffort(0, 0).steps == 0);
    CHECK(holdRetryEffort(2000, 0).steps == 0);
    CHECK(holdRetryEffort(2000, 2000).steps == 0);
    CHECK(holdRetryEffort(3, 1).steps == 0);
    CHECK(holdRetryEffort(2000, 1).steps == DefaultHoldMaxSteps);
    // A dense retry set still needs the full budget to gain a useful step.
    CHECK(holdRetryEffort(2000, 750).steps == total / 750);
    CHECK(holdRetryEffort(2000, 750).reserve == 0);
    CHECK(holdRetryEffort(2000, 1).reserve == 0);
    const auto [first, reserve] = holdRetryEffort(2000, 137);
    REQUIRE(first == total / 2 / 137);
    REQUIRE(reserve == total / 2);
    const auto second = holdExtraEffort(reserve, 18, first);
    CHECK(second > first);
    CHECK(first * 137 + second * 18 <= total);
    CHECK(holdExtraEffort(reserve, 137, first) == 0);
    CHECK(holdExtraEffort(reserve, 1, first) == DefaultHoldMaxSteps);
}

TEST_CASE("Payload hold: extra steps are opt-in and respect both limits", "[cdc][bit_model]") {
    CHECK(holdExtraEffort(0, 3, 100) == 0);
    CHECK(holdExtraEffort(300, 0, 100) == 0);
    CHECK(holdExtraEffort(300, 3, 100) == 0);
    CHECK(holdExtraEffort(305, 3, 100) == 101);
    CHECK(holdExtraEffort(DefaultHoldMaxSteps * 5, 3, 100) == DefaultHoldMaxSteps);
    CHECK(holdExtraEffort(DefaultHoldMaxSteps * 5, 3, DefaultHoldMaxSteps) == 0);
    CHECK(holdRetryEffort(2000, 1, DefaultHoldMaxSteps * 2).steps == DefaultHoldMaxSteps * 2);
    CHECK(holdRetryEffort(2000, 1, 8000).steps == 0);
    CHECK(holdExtraEffort(DefaultHoldMaxSteps * 5, 3, DefaultHoldMaxSteps, DefaultHoldMaxSteps * 2) ==
          DefaultHoldMaxSteps * 5 / 3);
    CHECK(holdExtraEffort(DefaultHoldMaxSteps * 5, 1, 8, 9) == 9);
}

TEST_CASE("Payload hold: a fixed word enable is shared only within one mode", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic clk, input logic [1:0] mode, input logic [127:0] data);
            logic [127:0] payload;
            always_ff @(posedge clk)
                if (mode[1]) payload <= ~data;
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    REQUIRE(query.payload.size() == 128);
    query.case_assumptions.push_back({model.value(design["mode"])[1], false, "mode[1]"});

    // Budget one decision per lane and one evaluation of the common selector.
    query.effort = 129;
    const auto proof = sourceInvariant(model, query, inputs);
    REQUIRE(proof);
    CHECK(proof->source_invariant);
    CHECK(proof->assumptions.size() == 1);
    query.case_assumptions.front().high = true;
    CHECK_FALSE(sourceInvariant(model, query, inputs));
    query.case_assumptions.front().high = false;
    query.effort = 128;
    CHECK_FALSE(sourceInvariant(model, query, inputs));
    query.effort = 4096;
    query.case_assumptions.front().bit = query.payload[0];
    CHECK_FALSE(sourceInvariant(model, query, inputs));
}

TEST_CASE("Payload hold: prove a reset guard even if the sender cone exhausts its budget", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, por_n, clear, local_data, bypass, input logic [1023:0] data);
            logic payload, armed, sample, mixed;
            always_ff @(posedge a or negedge por_n)
                if (!por_n) payload <= 0;
                else payload <= &data;
            always_ff @(posedge b or negedge por_n)
                if (!por_n) armed <= 0;
                else if (clear) armed <= 0;
            always_ff @(posedge b) begin
                sample <= armed ? payload : local_data;
                mixed <= (armed || bypass) ? payload : local_data;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.capture = model.value(design["sample"]);
    query.declared_resets.push_back({model.value(design["por_n"])[0], false, false, "por_n"});
    query.effort = 128;
    const auto check = receiverInvariant(model, query, inputs);
    REQUIRE(check);
    CHECK(check->reset_masked);
    CHECK_FALSE(check->receiver_invariant);
    CHECK_FALSE(check->source_invariant);
    query.capture = model.value(design["mixed"]);
    CHECK_FALSE(receiverInvariant(model, query, inputs));
    query.capture = model.value(design["sample"]);
    query.declared_resets.clear();
    CHECK_FALSE(receiverInvariant(model, query, inputs));
}

TEST_CASE("Payload review: isolate reset guards across receiver groups", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, por_n, clear, local_data, bypass, input logic [1023:0] data);
            logic payload, armed, noise;
            logic [64:0] sample, mixed;
            always_ff @(posedge a) payload <= local_data;
            always_ff @(posedge b or negedge por_n) begin
                if (!por_n) begin
                    noise <= 0;
                    armed <= 0;
                end else begin
                    noise <= &data;
                    if (clear) armed <= 0;
                end
            end
            always_ff @(posedge b) begin
                sample <= {armed ? payload : local_data, {64{noise}}};
                mixed <= {armed ? payload : local_data, {63{noise}}, bypass ? payload : local_data};
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.capture = model.value(design["sample"]);
    query.declared_resets.push_back({model.value(design["por_n"])[0], false, false, "por_n"});
    // Only bit 64 reads the payload. The reduction feeding bits 0..63
    // cannot enable this transfer and exceeds the proof budget by itself.
    query.effort = 128;
    const auto check = receiverInvariant(model, query, inputs);
    CHECK((check && check->reset_masked));
    query.capture = model.value(design["mixed"]);
    CHECK_FALSE(receiverInvariant(model, query, inputs));
    query.effort = 4096;
    CHECK_FALSE(receiverInvariant(model, query, inputs));
}

TEST_CASE("Payload review: share a broadcast cone but keep the last reader distinct", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a,b,d, input logic [127:0] flags);
            logic payload, delayed;
            logic [128:0] dest;
            always_ff @(posedge a) begin
                payload <= d;
                delayed <= payload;
            end
            always_ff @(posedge b) dest <= {payload, {128{delayed ^ (^flags)}}};
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.capture = model.value(design["dest"]);
    REQUIRE(query.capture.size() == 129);
    query.is_reset = [](const ValueSymbol&, uint32_t, bool) { return false; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    query.effort = 300;
    const auto answer = searchHold(model, query, inputs);
    REQUIRE(inputs.groups.size() == 3);
    CHECK(inputs.groups[0].leaves == model.value(design["delayed"]));
    CHECK(inputs.groups[1].leaves == inputs.groups[0].leaves);
    CHECK(inputs.groups[1].readers == std::vector<uint64_t>{~uint64_t(0)});
    CHECK(inputs.groups[2].leaves == query.payload);
    CHECK(inputs.groups[2].readers == std::vector<uint64_t>{1});
    CHECK_FALSE(answer.check.status == HoldCheck::Status::Proven);
    query.effort = inputs.steps - 1;
    REQUIRE(searchHold(model, query, inputs).check.step_limit);

    // Removing only the last bit removes the path from payload to dest.
    query.capture.pop_back();
    query.effort = 300;
    const auto isolated = searchHold(model, query, inputs);
    CHECK(isolated.check.status == HoldCheck::Status::Proven);
    CHECK(isolated.check.reason.starts_with("No bit of "));
}

TEST_CASE("Payload review: retain sparse reads of a wide source", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a,b,en,input logic [703:0] x);
            logic [703:0] source;
            logic [2:0] dest;
            always_ff @(posedge a) source <= x;
            always_ff @(posedge b) if (en) dest <= {source[703], ~source[25], source[2]};
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldQuery query;
    query.payload = model.value(design["source"]);
    query.capture = model.value(design["dest"]);
    const auto lanes = captureCopies(model, query);
    REQUIRE(lanes.size() == 2);
    CHECK(lanes[0].source_select == "[2]");
    CHECK(lanes[0].dest_select == "[0]");
    CHECK(lanes[1].source_select == "[703]");
    CHECK(lanes[1].dest_select == "[2]");
    CHECK(lanes[1].guarded);
    query.effort = 700;
    CHECK(captureCopies(model, query).empty());
}

TEST_CASE("Payload review: identify copied lanes through reset and feedback", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, rn, en, input logic [5:0] x);
            logic [0:5] source;
            logic [6:0] dest;
            always_ff @(posedge a) source <= x;
            always_ff @(posedge b or negedge rn)
                if (!rn) dest <= 7'b0000010;
                else if (en) dest <= {source[5], source[0], 1'b0, ~source[3],
                                      source[1] ^ source[2], source[4], source[0]};
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldQuery query;
    query.payload = model.value(design["source"]);
    query.capture = model.value(design["dest"]);
    const auto lanes = captureCopies(model, query);
    REQUIRE(lanes.size() == 4);
    for (const auto& lane : lanes)
        CHECK(lane.guarded);
    CHECK(lanes[0].source_select == "[0]");
    CHECK(lanes[0].dest_select == "[0]");
    CHECK(lanes[1].source_select == "[4]");
    CHECK(lanes[1].dest_select == "[1]");
    CHECK(lanes[2].source_select == "[0]");
    CHECK(lanes[2].dest_select == "[5]");
    CHECK(lanes[3].source_select == "[5]");
    CHECK(lanes[3].dest_select == "[6]");
    query.effort = 1;
    CHECK(captureCopies(model, query).empty());
}

TEST_CASE("Payload review: ignore data copied only by an asynchronous load", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, reset, en, input logic [1:0] x);
            logic [1:0] source, high, low, nested;
            always_ff @(posedge a) source <= x;
            always_ff @(posedge b or posedge reset)
                if (reset) high <= {source[1], source[1]};
                else if (en) high[0] <= source[0];
            always_ff @(posedge b or negedge reset)
                if (!reset) low <= {source[1], ~source[1]};
                else low[0] <= source[0];
            always_ff @(posedge b or negedge reset)
                if (!reset) nested <= 0;
                else begin
                    if (!reset && en) nested[1] <= source[1];
                    if (en) nested[0] <= source[0];
                end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldQuery query;
    query.payload = model.value(design["source"]);
    for (const auto& [name, gated] : {std::pair{"high", true}, std::pair{"low", false}, std::pair{"nested", true}}) {
        query.capture = model.value(design[name]);
        const auto lanes = captureCopies(model, query);
        REQUIRE(lanes.size() == 1);
        CHECK(lanes.front().guarded == gated);
        CHECK(lanes.front().source_select == "[0]");
        CHECK(lanes.front().dest_select == "[0]");
    }
}

TEST_CASE("Payload hold: a persistent completion crosses before data is used", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, ra_n, rb_n, finish, next, bypass);
            logic done, data, loose, first, second, stale, out, early, alternate, old;
            always_ff @(posedge a or negedge ra_n)
                if (!ra_n) begin done <= 0; data <= 0; loose <= 0; end
                else begin
                    done <= done || finish;
                    if (!done) data <= next;
                    loose <= next;
                end
            always_ff @(posedge b or negedge rb_n)
                if (!rb_n) begin first <= 0; second <= 0; stale <= 1; end
                else begin first <= done; second <= first; stale <= first; end
            always_ff @(posedge b) begin
                if (second) out <= data;
                if (first) early <= data;
                if (second || bypass) alternate <= data;
                if (stale) old <= data;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["data"]);
    query.capture = model.value(design["out"]);
    for (auto pin : {"ra_n", "rb_n"})
        query.declared_resets.push_back({model.value(design[pin])[0], false, false, pin});
    auto proof = sourceInvariant(model, query, inputs);
    REQUIRE(proof);
    CHECK(proof->completion_invariant);
    CHECK_FALSE(proof->source_invariant);
    HoldCheck stopped;
    query.effort = 1;
    CHECK_FALSE(sourceInvariant(model, query, inputs, &stopped));
    REQUIRE(stopped.step_limit);
    CHECK(std::string_view(stopped.step_limit->phase) == "completion");
    CHECK(stopped.step_limit->spent + stopped.step_limit->requested > query.effort);
    const auto initial = stopped.step_limit;
    CHECK_FALSE(sourceInvariant(model, query, inputs, &stopped));
    CHECK(stopped.step_limit == initial);
    query.effort = DefaultHoldMaxSteps;
    query.sync_stages = 3;
    CHECK_FALSE(sourceInvariant(model, query, inputs));
    query.sync_stages = 2;
    for (auto name : {"early", "alternate", "old"}) {
        query.capture = model.value(design[name]);
        CHECK_FALSE(sourceInvariant(model, query, inputs));
    }
    query.capture = model.value(design["out"]);
    query.declared_resets.pop_back();
    CHECK_FALSE(sourceInvariant(model, query, inputs));
}

TEST_CASE("Payload hold: completion crosses from a common gated source clock", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, open, ra_n, rb_n, finish, next);
            logic held, data, done, first, second, out, other, late;
            always_latch if (!a) held <= open;
            wire gate = a & held;
            always_ff @(posedge gate or negedge ra_n)
                if (!ra_n) begin data <= 0; done <= 0; end
                else begin
                    done <= done || finish;
                    if (!done) data <= next;
                end
            always_ff @(posedge a or negedge ra_n)
                if (!ra_n) other <= 0;
                else if (!done) other <= next;
            always_ff @(posedge b or negedge rb_n)
                if (!rb_n) begin first <= 0; second <= 0; end
                else begin first <= done; second <= first; end
            always_ff @(posedge b) begin
                if (second) out <= data;
                if (second) late <= other;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    for (auto pin : {"ra_n", "rb_n"})
        query.declared_resets.push_back({model.value(design[pin])[0], false, false, pin});
    query.payload = model.value(design["other"]);
    query.capture = model.value(design["late"]);
    CHECK_FALSE(sourceInvariant(model, query, inputs));
    query.payload = model.value(design["data"]);
    query.capture = model.value(design["out"]);
    const auto proof = sourceInvariant(model, query, inputs);
    REQUIRE(proof);
    CHECK(proof->completion_invariant);
}

TEST_CASE("Payload hold: completion through mutually exclusive controller branches", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, c, ra_n, rb_n, finish, next);
            logic [2:0] state, foreign;
            logic select, remote, data, other, first, second, f1, f2, out, unknown;
            always_ff @(posedge c) remote <= next;
            always_ff @(posedge a or negedge ra_n)
                if (!ra_n) begin
                    state <= 4; foreign <= 4; data <= 0; other <= 0; select <= 0;
                end else begin
                    select <= next;
                    if (state == 4) state <= select ? 3'b001 : 3'b010;
                    else if (finish) state <= 7;
                    if (foreign == 4) foreign <= remote ? 3'b001 : 3'b010;
                    else if (finish) foreign <= 7;
                    if (state != 7) data <= next;
                    if (foreign != 7) other <= next;
                end
            always_ff @(posedge b or negedge rb_n)
                if (!rb_n) begin first <= 0; second <= 0; f1 <= 0; f2 <= 0; end
                else begin
                    first <= state == 7; second <= first;
                    f1 <= foreign == 7; f2 <= f1;
                end
            always_ff @(posedge b) begin
                if (second) out <= data;
                if (f2) unknown <= other;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    for (auto pin : {"ra_n", "rb_n"})
        query.declared_resets.push_back({model.value(design[pin])[0], false, false, pin});
    query.payload = model.value(design["other"]);
    query.capture = model.value(design["unknown"]);
    CHECK_FALSE(sourceInvariant(model, query, inputs));
    query.payload = model.value(design["data"]);
    query.capture = model.value(design["out"]);
    const auto proof = sourceInvariant(model, query, inputs);
    REQUIRE(proof);
    CHECK(proof->completion_invariant);
}

TEST_CASE("Payload hold: completion through a mixed old and new code can be premature", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, ra_n, rb_n, finish, next);
            logic [1:0] state;
            logic data, first, second, out;
            wire done = state == 2'b01;
            always_ff @(posedge a or negedge ra_n)
                if (!ra_n) begin state <= 0; data <= 0; end
                else begin
                    state <= {!(done || finish), 1'b1};
                    if (!done) data <= next;
                end
            always_ff @(posedge b or negedge rb_n)
                if (!rb_n) begin first <= 0; second <= 0; end
                else begin first <= done; second <= first; end
            always_ff @(posedge b) if (second) out <= data;
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["data"]);
    query.capture = model.value(design["out"]);
    for (auto pin : {"ra_n", "rb_n"})
        query.declared_resets.push_back({model.value(design[pin])[0], false, false, pin});
    // A 00 to 11 transition may be sampled as 01 while data can still change.
    CHECK_FALSE(sourceInvariant(model, query, inputs));
}

TEST_CASE("Payload hold: completion through a decoded state needs an absorbing code", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, ra_n, rb_n, finish, next, again);
            logic [4:0] state, pulse;
            logic data, changing, early, first, second, p1, p2, out, sampled, unstable;
            always_ff @(posedge a or negedge ra_n)
                if (!ra_n) begin
                    state <= 5'b10010;
                    pulse <= 5'b10010;
                    data <= 1;
                    changing <= 0;
                    early <= 0;
                end else begin
                    if (finish) begin state <= 5'b11001; pulse <= 5'b11001; end
                    if (again) pulse <= 5'b10010;
                    if (state != 5'b11001) data <= next;
                    if (pulse != 5'b11001) changing <= next;
                    if (again || state != 5'b11001) early <= next;
                end
            always_ff @(posedge b or negedge rb_n)
                if (!rb_n) begin first <= 0; second <= 0; p1 <= 0; p2 <= 0; end
                else begin
                    first <= state == 5'b11001;
                    second <= first;
                    p1 <= pulse == 5'b11001;
                    p2 <= p1;
                end
            always_ff @(posedge b) begin
                if (second) out <= data;
                if (second) sampled <= early;
                if (p2) unstable <= changing;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    for (auto pin : {"ra_n", "rb_n"})
        query.declared_resets.push_back({model.value(design[pin])[0], false, false, pin});
    auto probe = [&](const char* q, const char* dest) {
        query.payload = model.value(design[q]);
        query.capture = model.value(design[dest]);
        const auto result = sourceInvariant(model, query, inputs);
        return result && result->completion_invariant;
    };
    CHECK(probe("data", "out"));
    CHECK_FALSE(probe("early", "sampled"));
    CHECK_FALSE(probe("changing", "unstable"));
}

TEST_CASE("Payload hold: completion through a second controller excludes premature entry", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, ra_n, rb_n, finish, next, bypass);
            logic [4:0] inner;
            logic [5:0] outer, unsafe;
            logic data, first, second, p1, p2, out, bad;
            always_ff @(posedge a or negedge ra_n)
                if (!ra_n) begin
                    inner <= 5'b10010;
                    outer <= 6'b010000;
                    unsafe <= 6'b010000;
                    data <= 1;
                end else begin
                    if (finish) inner <= 5'b11001;
                    if (inner != 5'b11001) data <= next;
                    if (inner == 5'b11001) outer <= 6'b001100;
                    if (inner == 5'b11001 || bypass) unsafe <= 6'b001100;
                end
            always_ff @(posedge b or negedge rb_n)
                if (!rb_n) begin first <= 0; second <= 0; p1 <= 0; p2 <= 0; end
                else begin
                    first <= outer == 6'b001100;
                    second <= first;
                    p1 <= unsafe == 6'b001100;
                    p2 <= p1;
                end
            always_ff @(posedge b) begin
                if (second) out <= data;
                if (p2) bad <= data;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["data"]);
    for (auto pin : {"ra_n", "rb_n"})
        query.declared_resets.push_back({model.value(design[pin])[0], false, false, pin});
    query.capture = model.value(design["out"]);
    const auto proof = sourceInvariant(model, query, inputs);
    REQUIRE(proof);
    CHECK(proof->completion_invariant);
    CHECK(proof->reason.find("inner") != std::string::npos);
    query.capture = model.value(design["bad"]);
    CHECK_FALSE(sourceInvariant(model, query, inputs));
}

TEST_CASE("Payload hold: a wide receiver must not starve sender induction", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, rst_n, guard_n, open, d, input logic [4095:0] controls);
            logic [127:0] payload;
            logic first, second, sample;
            always_ff @(posedge b or negedge guard_n)
                if (!guard_n) begin first <= 0; second <= 0; end
                else begin first <= open; second <= first; end
            always_ff @(posedge a or negedge rst_n)
                if (!rst_n) payload <= 0;
                else if (second) payload <= {128{d}};
            always_ff @(posedge b) sample <= ^controls ^ ^payload;
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.capture = model.value(design["sample"]);
    query.declared_resets.push_back({model.value(design["rst_n"])[0], false, false, "rst_n"});
    query.declared_resets.push_back({model.value(design["guard_n"])[0], false, false, "guard_n"});
    query.case_assumptions.push_back({model.value(design["open"])[0], false, "open"});
    // Full sender induction needs 130 bits. Walking the receiver first
    // consumes this budget before the wide sender pass can start.
    query.effort = 6000;
    const auto proof = sourceInvariant(model, query, inputs);
    REQUIRE(proof);
    CHECK(proof->reset_invariant);
    CHECK(proof->reason.find("130 register bits") != std::string::npos);
    query.case_assumptions.clear();
    query.effort = DefaultHoldMaxSteps;
    CHECK_FALSE(sourceInvariant(model, query, inputs));
}

TEST_CASE("Payload hold: induction follows a FIFO writer held in reset", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, c, writer_n, reader_n, write, next);
            logic pointer, first, second, data, sample;
            always_ff @(posedge a or negedge writer_n)
                if (!writer_n) pointer <= 0;
                else pointer <= write;
            always_ff @(posedge b or negedge reader_n)
                if (!reader_n) begin first <= 0; second <= 0; data <= 0; end
                else begin
                    first <= pointer;
                    second <= first;
                    if (second) data <= next;
                end
            always_ff @(posedge c) sample <= data;
        endmodule
    )");
    auto probe = [&](bool asserted, bool reader) {
        BitModel raw(*design.result.compilation);
        BitModel::ScalarLevels levels{{&design["writer_n"], !asserted}};
        BitModel model(*design.result.compilation, levels);
        HoldInputs inputs;
        HoldQuery query;
        query.payload = model.value(design["data"]);
        query.capture = model.value(design["sample"]);
        auto reset = raw.value(design["reader_n"]);
        query.original_model = [&]() -> BitModel& { return raw; };
        const std::map<uint32_t, bool> pins;
        query.original_inputs = [&]() -> const auto& { return pins; };
        query.original_reset = [&](const auto&) -> const Word& { return reset; };
        if (reader)
            query.declared_resets.push_back({model.value(design["reader_n"])[0], false, false, "reader_n"});
        return sourceInvariant(model, query, inputs);
    };
    CHECK_FALSE(probe(false, true));
    CHECK_FALSE(probe(true, false));
    const auto proof = probe(true, true);
    REQUIRE(proof);
    CHECK(proof->reset_invariant);
    CHECK(proof->assumptions.front().find("reader_n low") != std::string::npos);
    CHECK(proof->assumptions.back().find("pointer") != std::string::npos);
}

TEST_CASE("Payload hold: induction follows the live supports of a disabled write", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, ra_n, rb_n, rn_n, enable);
            logic [63:0] noise;
            logic first, second, payload, sample;
            always_ff @(posedge a or negedge rn_n)
                if (!rn_n) noise <= '1;
                else noise <= {noise[62:0], noise[63]};
            always_ff @(posedge b or negedge rb_n)
                if (!rb_n) begin first <= 0; second <= 0; end
                else begin first <= enable; second <= first; end
            always_ff @(posedge a or negedge ra_n)
                if (!ra_n) payload <= 0;
                else if (second) payload <= |noise;
            always_ff @(posedge b) sample <= payload;
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.capture = model.value(design["sample"]);
    for (auto name : {"ra_n", "rb_n", "rn_n"})
        query.declared_resets.push_back({model.value(design[name])[0], false, false, name});
    query.case_assumptions.push_back({model.value(design["enable"])[0], false, "enable"});
    query.effort = 1800;
    const auto proof = sourceInvariant(model, query, inputs);
    REQUIRE(proof);
    REQUIRE(proof->reset_invariant);
    CHECK(proof->reason.find("3 register bits") != std::string::npos);
    CHECK(proof->assumptions.front().find("ra_n low, rb_n low") != std::string::npos);
    CHECK(proof->assumptions.front().find("rn_n") == std::string::npos);

    // A dropped predecessor must invalidate the next stage and the sender.
    query.effort = DefaultHoldMaxSteps;
    query.case_assumptions.clear();
    CHECK_FALSE(sourceInvariant(model, query, inputs));
    query.case_assumptions.push_back({model.value(design["enable"])[0], false, "enable"});
    query.declared_resets.erase(query.declared_resets.begin() + 1);
    CHECK_FALSE(sourceInvariant(model, query, inputs));
}

TEST_CASE("Payload hold: an input pipeline can settle before an event filter fills", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic usb, sys, slow, por_n, sys_n, pin, data);
            logic first, second, alert, short_alert, split_alert;
            logic [3:0] history, split;
            logic [3:0] event_q;
            logic sample, short_sample, split_sample;
            logic [2:0] count;
            wire [3:0] samples = {history[2:0], !second && !count[2]};
            always_ff @(posedge usb or negedge por_n)
                if (!por_n) begin
                    count <= 0;
                    first <= 0;
                    second <= 0;
                    history <= 0;
                    alert <= 0;
                    short_alert <= 0;
                end else begin
                    count <= count + 1;
                    first <= pin;
                    second <= first;
                    history <= samples;
                    if (&samples || ~|samples) alert <= samples[0];
                    short_alert <= &history[1:0];
                end
            always_ff @(posedge slow or negedge por_n)
                if (!por_n) begin
                    split <= 0;
                    split_alert <= 0;
                end else begin
                    split <= {split[2:0], !second};
                    split_alert <= &split;
                end
            always_ff @(posedge sys or negedge sys_n)
                if (!sys_n) event_q <= 0;
                else event_q <= {data, split_alert, short_alert, alert};
            always_ff @(posedge usb) sample <= event_q[0];
            always_ff @(posedge usb) short_sample <= event_q[1];
            always_ff @(posedge usb) split_sample <= event_q[2];
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["event_q"]);
    query.capture = model.value(design["sample"]);
    query.declared_resets.push_back({model.value(design["sys_n"])[0], false, false, "sys_n"});
    query.declared_resets.push_back({model.value(design["por_n"])[0], false, false, "por_n"});
    query.case_assumptions.push_back({model.value(design["pin"])[0], true, "pin"});
    auto check = sourceInvariant(model, query, inputs);
    REQUIRE(check);
    CHECK(check->invariant_bits.size() == 1);
    REQUIRE_FALSE(check->assumptions.empty());
    CHECK(check->assumptions.front().find("asserted together: por_n low, sys_n low") != std::string::npos);
    CHECK_FALSE(check->source_invariant);
    CHECK_FALSE(check->reset_invariant);
    for (const auto* other : {"short_sample", "split_sample"}) {
        query.capture = model.value(design[other]);
        CHECK_FALSE(sourceInvariant(model, query, inputs));
    }
    query.capture = model.value(design["sample"]);
    query.case_assumptions.front().high = false;
    CHECK_FALSE(sourceInvariant(model, query, inputs));
    query.case_assumptions.front().high = true;
    query.declared_resets.pop_back();
    CHECK_FALSE(sourceInvariant(model, query, inputs));
}

TEST_CASE("Payload hold: a direct capture needs no launch next-state expansion", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, rst_n, enable, input logic [511:0] data);
            logic payload, direct, conditional;
            always_ff @(posedge a or negedge rst_n)
                if (!rst_n) payload <= 0;
                else payload <= ^data;
            always_ff @(posedge b or negedge rst_n)
                if (!rst_n) direct <= 0;
                else direct <= payload;
            always_ff @(posedge b or negedge rst_n)
                if (!rst_n) conditional <= 0;
                else if (enable) conditional <= payload;
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.is_reset = [](const ValueSymbol& pin, uint32_t, bool high) { return pin.name == "rst_n" && !high; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    query.effort = 256;
    query.capture = model.value(design["direct"]);
    const auto direct = searchHold(model, query, inputs);
    CHECK(direct.check.status == HoldCheck::Status::Unproven);
    CHECK(direct.no_condition);
    CHECK(direct.check.reason.find("at every b edge") != std::string::npos);

    // The enable still requires a hold check, even when the source is expensive.
    query.capture = model.value(design["conditional"]);
    const auto conditional = searchHold(model, query, inputs);
    CHECK_FALSE(conditional.no_condition);
    CHECK(conditional.check.status == HoldCheck::Status::Unproven);
}

TEST_CASE("Payload hold: startup reachability keeps a partial trace out of the verdict", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, send, aux, d, output logic capture);
            logic req = 0, r1 = 0, r2 = 0, a1 = 0, a2 = 0, live, payload;
            always_ff @(posedge a) begin
                {a2, a1} <= {a1, r2};
                live <= live && aux;
                if (send && !req && !a2) req <= 1; else if (a2) req <= 0;
                if ((send && !req && !a2) || live) payload <= d;
            end
            always_ff @(posedge b) begin
                {r2, r1} <= {r1, req};
                if (r2) capture <= payload;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.capture = model.value(design["capture"]);
    query.is_reset = [](const ValueSymbol&, uint32_t, bool) { return false; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    // Enough for the ordinary proof, too little for the startup search.
    query.effort = 8192;
    const auto stopped = searchHold(model, query, inputs).check;
    REQUIRE(stopped.status == HoldCheck::Status::Unproven);
    CHECK_FALSE(stopped.initial_state_reachability);
    CHECK(stopped.trace.empty());
    REQUIRE(stopped.step_limit);
    CHECK(std::string_view(stopped.step_limit->phase) == "initial_state_reachability");
    CHECK(stopped.step_limit->tracked_bits == 8);
    CHECK(stopped.step_limit->spent + stopped.step_limit->requested > query.effort);

    query.effort = DefaultHoldMaxSteps;
    const auto check = searchHold(model, query, inputs).check;
    REQUIRE(check.status == HoldCheck::Status::Conditional);
    REQUIRE(check.initial_state_reachability);
    const auto& boot = *check.initial_state_reachability;
    CHECK(boot.reset_edges.empty());
    CHECK(boot.reset_inputs.empty());
    CHECK(boot.power_up == boot.release_state);
    CHECK(std::ranges::find(boot.power_up, "live=1") != boot.power_up.end());
}

TEST_CASE("Payload hold: split samples require a complete replay within budget", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, send, d, output logic capture);
            logic req = 0, r1 = 0, r2 = 0, ack = 0, a1 = 0, a2 = 0, payload = 1;
            always_ff @(posedge a) begin
                {a2, a1} <= {a1, ack};
                if (send && !req && !a2) begin req <= 1; payload <= d; end
                else if (a2) req <= 0;
            end
            always_ff @(posedge b) begin
                {ack, r2, r1} <= {r1, r1, req};
                if (r2) capture <= payload;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.capture = model.value(design["capture"]);
    query.is_reset = [](const ValueSymbol&, uint32_t, bool) { return false; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    query.effort = 16384;
    const auto stopped = searchHold(model, query, inputs).check;
    CHECK(stopped.status == HoldCheck::Status::Unproven);
    CHECK(stopped.trace.empty());
    CHECK_FALSE(stopped.fanout_check);
    REQUIRE(stopped.step_limit);
    CHECK(std::string_view(stopped.step_limit->phase) == "fanout_sensitivity");
    CHECK(stopped.step_limit->tracked_bits == 8);
    CHECK(stopped.step_limit->spent + stopped.step_limit->requested > query.effort);

    query.effort = DefaultHoldMaxSteps;
    const auto check = searchHold(model, query, inputs).check;
    CHECK(check.status == HoldCheck::Status::Unproven);
    CHECK_FALSE(check.step_limit);
    REQUIRE(check.fanout_check);
    const auto& boot = check.fanout_check->startup;
    CHECK(boot.reset_edges.empty());
    CHECK(boot.power_up == boot.release_state);
    CHECK(std::ranges::find(boot.power_up, "payload=1") != boot.power_up.end());
}

TEST_CASE("Payload hold: equivalent split searches leave room for a different upper lane", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, send, drop, input logic [15:0] d, output logic [15:0] capture, mixed);
            logic req = 0, r1 = 0, r2 = 0, ack = 0, a1 = 0, a2 = 0, seen = 0;
            logic [15:0] payload, level = 16'h8000;
            always_ff @(posedge a) begin
                {a2, a1} <= {a1, ack};
                if (send && !req && !a2) begin req <= 1; payload <= d; end
                else if (a2) req <= 0;
            end
            always_ff @(posedge b) begin
                {ack, seen, r2, r1} <= {r1, r2, r1, req};
                if (r2 && !seen) capture[14:0] <= payload[14:0];
                if (r2) capture[15] <= payload[15];
                level <= level & {16{!drop}};
                for (int i = 0; i < 16; ++i)
                    if (r2 && (!seen || level[i])) mixed[i] <= payload[i];
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    SECTION("Different capture function") {
        query.capture = model.value(design["capture"]);
    }
    SECTION("Same function with a different initial value") {
        query.capture = model.value(design["mixed"]);
    }
    query.is_reset = [](const ValueSymbol&, uint32_t, bool) { return false; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    query.effort = 1u << 17;
    const auto check = searchHold(model, query, inputs).check;
    INFO(check.reason);
    CHECK(check.status == HoldCheck::Status::Unproven);
    CHECK_FALSE(check.step_limit);
    REQUIRE(check.fanout_check);
    REQUIRE_FALSE(check.fanout_check->trace.empty());
    CHECK(check.fanout_check->trace.back().find("payload[15]") != std::string::npos);
}

TEST_CASE("Payload hold: repeated startup searches leave room for a distinct release", "[cdc][bit_model]") {
    // Only bit 15 needs two sender reset edges to block the extra write.
    const Design design(R"(
        module top(input logic clk_a, clk_b, rst_n, send, aux, input logic [15:0] d, output logic [15:0] data_b);
            logic req_a, r1, r2, ack_b, a1, a2, seen;
            logic [15:0] data_a, warm = 16'h7fff, ready = 0;
            logic warm_b = 0, ready_b = 0;

            always_ff @(posedge clk_a) begin
                warm <= '1;
                if (!rst_n) ready <= warm;
            end
            always_ff @(posedge clk_b) begin
                warm_b <= 1;
                if (!rst_n) ready_b <= warm_b;
            end
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) {a2, a1, req_a, data_a} <= '0;
                else begin
                    {a2, a1} <= {a1, ack_b};
                    if (!req_a && !a2 && send) begin
                        req_a <= 1;
                        data_a <= d;
                    end else if (a2) req_a <= 0;
                    for (int i = 0; i < 16; ++i)
                        if (aux && a2 && !ready[i]) data_a[i] <= d[i];
                end
            always_ff @(posedge clk_b or negedge rst_n)
                if (!rst_n) {seen, r2, ack_b, r1, data_b} <= '0;
                else begin
                    {seen, r2, ack_b, r1} <= {r2, r1, r1, req_a};
                    if (r2 && (!seen || !ready_b)) data_b <= data_a;
                end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["data_a"]);
    query.capture = model.value(design["data_b"]);
    query.is_reset = [](const ValueSymbol& pin, uint32_t, bool high) { return pin.name == "rst_n" && !high; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    query.effort = 1u << 19;
    const auto check = searchHold(model, query, inputs).check;
    INFO(check.reason);
    CHECK_FALSE(check.step_limit);
    REQUIRE(check.status == HoldCheck::Status::Conditional);
    REQUIRE(check.initial_state_reachability);
    CHECK(check.initial_state_reachability->reset_edges.size() == 2);
    REQUIRE(check.trace.size() == 7);
    CHECK(check.trace.back().find("data_a[15]") != std::string::npos);
}

TEST_CASE("Payload hold: inactive reset branches need no evaluation", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, clear, en, input logic [511:0] data);
            logic payload, direct, conditional;
            always_ff @(posedge a or negedge clear)
                if (!clear) payload <= 0;
                else payload <= ^data;
            always_ff @(posedge b) direct <= payload;
            always_ff @(posedge b or negedge clear)
                if (!clear) conditional <= 0;
                else if (en) conditional <= payload;
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    // Force reset inference to test both levels of clear.
    query.is_reset = [](const ValueSymbol&, uint32_t, bool) { return false; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    query.capture = model.value(design["direct"]);
    query.effort = 128;
    const auto limited = searchHold(model, query, inputs).check;
    REQUIRE(limited.step_limit);
    CHECK(std::string_view(limited.step_limit->phase) == "reset_candidate");
    CHECK(limited.step_limit->budget == 128);
    CHECK(limited.step_limit->spent + limited.step_limit->requested > 128);
    query.effort = 2560;
    const auto direct = searchHold(model, query, inputs);
    CHECK(direct.no_condition);
    CHECK(direct.check.reason.find("at every b edge") != std::string::npos);

    query.capture = model.value(design["conditional"]);
    // No other logic reuses the parity inputs. A second walk to
    // order their BDD levels would exhaust this budget.
    query.effort = 12500;
    const auto conditional = searchHold(model, query, inputs);
    CHECK_FALSE(conditional.no_condition);
    CHECK(conditional.check.status == HoldCheck::Status::Violated);
    CHECK_FALSE(conditional.check.trace.empty());
}

TEST_CASE("Payload hold: a partial clear cannot reset the whole transfer", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, clear, d, input logic [511:0] data);
            logic low, high, low_capture, high_capture;
            always_ff @(posedge a or negedge clear)
                if (!clear) low <= 0;
                else low <= ^data;
            always_ff @(posedge a or posedge clear)
                if (clear) high <= 0;
                else high <= ^data;
            always_ff @(posedge b) begin
                low_capture <= low ^ d;
                high_capture <= high ^ d;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.is_reset = [](const ValueSymbol&, uint32_t, bool) { return false; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    // Even with clear asserted, the capture follows d. The inactive
    // polarity would need to expand the entire parity tree.
    query.effort = 256;
    for (bool high : {false, true}) {
        CAPTURE(high);
        query.payload = model.value(design[high ? "high" : "low"]);
        query.capture = model.value(design[high ? "high_capture" : "low_capture"]);
        const auto result = searchHold(model, query, inputs);
        CHECK(result.no_condition);
        CHECK_FALSE(result.check.step_limit);
    }
}

TEST_CASE("Payload hold: a scan mux can keep either clear from settling the data", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, aux, clear, scan, bypass, d, en, input logic [511:0] data);
            logic payload, capture, state_q, parity, seeded, delayed, other, copy;
            wire reset_n = scan ? bypass : clear;
            logic mode;
            always_ff @(posedge a) mode <= d;
            wire selected = en ? aux : (mode ? ~a : a);
            always_ff @(posedge a) begin
                parity <= ^data;
                delayed <= clear & d;
                other <= clear & scan;
                state_q <= parity ^ d;
            end
            always_ff @(posedge selected or negedge reset_n)
                if (!reset_n) payload <= 0;
                else payload <= state_q;
            always_ff @(posedge b) capture <= payload;
            always_ff @(posedge selected or negedge reset_n)
                if (!reset_n) seeded <= 0;
                else seeded <= en ? delayed : other;
            always_ff @(posedge b) copy <= clear & seeded;
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.capture = model.value(design["capture"]);
    query.is_reset = [](const ValueSymbol&, uint32_t, bool) { return false; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    // Even if parity settles, d stays free. Neither clear alone
    // selects the reset arm, so expanding the parity tree cannot help.
    query.effort = 512;
    const auto result = searchHold(model, query, inputs);
    CHECK(result.no_condition);
    CHECK(result.check.reason.find("at every b edge") != std::string::npos);
    CHECK_FALSE(result.check.step_limit);

    // Low clear eventually makes both data arms zero. The unknown
    // selectors cannot prevent the reset, so copy is unconditional in operation.
    query.payload = model.value(design["seeded"]);
    query.capture = model.value(design["copy"]);
    const auto reset = searchHold(model, query, inputs);
    CHECK(reset.no_condition);
    CHECK(reset.check.reason.find("at every b edge") != std::string::npos);
}

TEST_CASE("Payload hold: parity must not separate the bits of a wide decoder", "[cdc][bit_model]") {
    auto check = [](const std::string& condition, bool guarded) {
        CAPTURE(condition, guarded);
        std::ostringstream code;
        code << R"(
            module top(input logic a, b, rst_n, d, input logic [15:0] addr, mask, input logic [3:0] aux, allow);
                logic [7:0] mask_q;
                logic valid_q;
                always_ff @(posedge a or negedge rst_n)
                    if (!rst_n) begin mask_q <= 0; valid_q <= 0; end
                    else begin mask_q <= mask[7:0]; valid_q <= allow[0]; end
                logic payload, capture, req, ack, a1, a2, r1, r2;
        )";
        code << "wire send = " << condition << ";\n"
             << "wire load = " << (guarded ? "send && req == a2" : "send") << ";\n";
        code << R"(
                always_ff @(posedge a or negedge rst_n)
                    if (!rst_n) begin payload <= 0; req <= 0; a1 <= 0; a2 <= 0; end
                    else begin
                        a1 <= ack; a2 <= a1;
                        if (send && req == a2) req <= ~req;
                        if (load) payload <= d;
                    end
                always_ff @(posedge b or negedge rst_n)
                    if (!rst_n) begin capture <= 0; ack <= 0; r1 <= 0; r2 <= 0; end
                    else begin
                        r1 <= req; r2 <= r1; ack <= r2;
                        if (r2 != ack) capture <= payload;
                    end
            endmodule
        )";
        const Design design(code.str());
        BitModel model(*design.result.compilation);
        HoldInputs inputs;
        HoldQuery query;
        query.payload = model.value(design["payload"]);
        query.capture = model.value(design["capture"]);
        query.is_reset = [](const ValueSymbol& pin, uint32_t, bool high) { return pin.name == "rst_n" && !high; };
        query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
        query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
        // A second send while the first is outstanding can change only
        // the unguarded payload.
        query.effort = 100000;
        const auto result = searchHold(model, query, inputs);
        CHECK(result.check.status == (guarded ? HoldCheck::Status::Proven : HoldCheck::Status::Violated));
        CHECK(result.check.trace.empty() == guarded);
        CHECK_FALSE(result.check.step_limit);
    };
    for (bool guarded : {true, false}) {
        check("(^addr) && (&(addr | mask))", guarded);
        check("(^addr) && (addr == mask)", guarded);
        // Here the reduction already pairs the words bit by bit.
        check("(^(addr & mask)) && (addr == 16'd36)", guarded);
        check("(^(addr ^ mask)) && (addr == 16'd36) && (&(addr | mask))", guarded);
        check("(^(addr ^ mask)) && (addr == 16'd36) && (&(addr | (mask & {16{aux[0]}})))", guarded);
        // Ordering aux must not split the address from a registered mask.
        check("(&(addr[7:0] | mask_q)) && ((^aux) && (&(aux | allow))) && (^addr[7:0])", guarded);
        check("(&(addr[7:0] | (mask_q & {8{valid_q}}))) && ((^aux) && (&(aux | allow))) && (^addr[7:0])", guarded);
    }
}

TEST_CASE("Payload hold: only a control that blocks every data path can clear a crossing", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic a, b, send, d, x, y, output logic masked, live, swapped, remote, external_pin);
            logic payload, active, foreign_active;
            always_ff @(posedge a) begin
                payload <= d;
                foreign_active <= send;
            end
            always_ff @(posedge b) active <= send;
            wire valid = active ? (payload && x) : y;
            wire first = payload ? x : y;
            wire second = payload ? y : x;
            logic held, gated, reset_by_payload;
            always_latch if (!b) held <= payload;
            wire gate = b && held;
            always_ff @(posedge gate) gated <= valid && !active;
            always_ff @(posedge b or posedge payload)
                if (payload) reset_by_payload <= 0;
                else reset_by_payload <= valid && !active;
            always_ff @(posedge b) begin
                masked <= valid && !active;
                live <= valid && active;
                swapped <= first && second;
                remote <= (foreign_active ? payload : y) && !foreign_active;
                external_pin <= (send ? payload : y) && !send;
            end
        endmodule
    )");
    BitModel model(*design.result.compilation);
    HoldInputs inputs;
    HoldQuery query;
    query.payload = model.value(design["payload"]);
    query.is_reset = [](const ValueSymbol&, uint32_t, bool) { return false; };
    query.is_clock = query.is_test = [](const ValueSymbol&, uint32_t) { return false; };
    query.same_clock = query.synchronous = [](const auto&, const auto&) { return false; };
    auto check = [&](const char* dest) {
        query.capture = model.value(design[dest]);
        return searchHold(model, query, inputs).check;
    };
    const auto blocked = check("masked");
    CHECK(blocked.status == HoldCheck::Status::Proven);
    CHECK(blocked.reason.starts_with("No bit of "));
    CHECK_FALSE(check("live").reason.starts_with("No bit of "));
    // The ideal value is x & y, but the two copies of the select can arrive apart.
    CHECK_FALSE(check("swapped").reason.starts_with("No bit of "));
    // Only receiver-side state can establish that two guards exclude one another.
    CHECK_FALSE(check("remote").reason.starts_with("No bit of "));
    CHECK_FALSE(check("external_pin").reason.starts_with("No bit of "));
    // A blocked D input says nothing about control of the clock or reset.
    REQUIRE(model.clocking(model.value(design["gated"])[0]).latches.size() == 1);
    CHECK_FALSE(check("gated").reason.starts_with("No bit of "));
    CHECK(check("reset_by_payload").reason.find("asynchronous control") != std::string::npos);
}

TEST_CASE("BitModel: division truncates toward zero and preserves the dividend sign on remainder", "[cdc][bit_model]") {
    const std::string code = R"(
        module top(input logic [4:0] a, b, input logic signed [4:0] s, t);
            logic [4:0] q, r, q3, r3;
            logic signed [4:0] sq, sr, neg, twice, half, overflow;
            assign q = a / (b | 5'd1);
            assign r = a % (b | 5'd1);
            assign q3 = a / 5'd3;
            assign r3 = a % 5'd3;
            assign sq = s / (t | 5'sd1);
            assign sr = s % (t | 5'sd1);
            assign neg = s % -5'sd3;
            assign twice = s / -5'sd2;
            assign half = s / 5'sd2;
            assign overflow = s / -5'sd1;
        endmodule
    )";
    CHECK(compare(code, 142, 256) == 10 * 5 * 256);

    const Design design(R"(
        module top(input logic [4:0] a, b, input logic [32:0] wide);
            logic [4:0] q, r;
            logic [32:0] by2, by3;
            assign q = a / b;
            assign r = a % b;
            assign by2 = wide / 33'd2;
            assign by3 = wide / 33'd3;
        endmodule
    )");
    BitModel model(*design.result.compilation);
    for (const auto* name : {"q", "r", "by3"})
        CHECK(readsOpaque(model.graph, model.value(design[name])));
    CHECK_FALSE(readsOpaque(model.graph, model.value(design["by2"])));
}

TEST_CASE("BitModel: correlated divisor bits can rule out zero", "[cdc][bit_model]") {
    const std::string code = R"(
        module top(input logic [4:0] a, b, input logic signed [4:0] s, t);
            logic [4:0] q, r;
            logic signed [4:0] sq, sr;
            assign q = a / (b == 0 ? 5'd1 : b);
            assign r = a % (b[1] ? 5'd9 : 5'd6);
            assign sq = s / (t == 0 ? -5'sd2 : t);
            assign sr = s % (t[0] ? -5'sd2 : 5'sd1);
        endmodule
    )";
    CHECK(compare(code, 61, 256) == 4 * 5 * 256);

    const Design design(R"(
        module top(input logic [4:0] a, b);
            logic [4:0] q, r;
            assign q = a / (b == 1 ? 5'd1 : b);
            assign r = a % (b[0] ? 5'd0 : 5'd2);
        endmodule
    )");
    BitModel model(*design.result.compilation);
    for (const auto* name : {"q", "r"})
        CHECK(readsOpaque(model.graph, model.value(design[name])));
}

TEST_CASE("BitModel: plain unpacked array reductions combine corresponding bits", "[cdc][bit_model]") {
    const std::string code = R"(
        module top(input logic [5:0] x, y, z);
            logic [5:0] rows [3:1];
            logic signed [5:0] ascending [6:8];
            logic [5:0] single [0:0];
            logic [5:0] any_bit, all_bits, parity, identity;
            assign rows = '{x, y, z};
            assign ascending = '{z, y, x};
            assign single = '{x};
            assign any_bit = rows.or();
            assign all_bits = ascending.and();
            assign parity = rows.xor();
            assign identity = single.xor();
        endmodule
    )";
    CHECK(compare(code, 123, 128) == 4 * 6 * 128);

    // Ignoring the iterator expression could silently remove the dependence on mask.
    const Design design(R"(
        module top(input logic [3:0] x, mask);
            logic [3:0] rows [1:0];
            logic [3:0] dynamic_rows[];
            logic [3:0] result, variable_size;
            assign rows = '{x, x};
            always_comb result = rows.or() with (item & mask);
            always_comb variable_size = dynamic_rows.or();
        endmodule
    )");
    BitModel model(*design.result.compilation);
    CHECK(readsOpaque(model.graph, model.value(design["result"])));
    CHECK(readsOpaque(model.graph, model.value(design["variable_size"])));
}

TEST_CASE("BitModel: binary bit counts and one-hot tests match slang", "[cdc][bit_model]") {
    const std::string code = R"(
        module top(input logic [6:0] req, input logic signed [4:0] extra);
            logic [31:0] population, zeros, ones;
            logic single_req, at_most_one, scalar, masked;
            assign population = $countones({req, extra});
            assign zeros = $countbits(req, 1'b0);
            assign ones = $countbits(extra, 1'b1);
            assign single_req = $onehot(req);
            assign at_most_one = $onehot0(extra);
            assign scalar = $onehot0(req[3]);
            assign masked = $onehot((req ^ 7'b0010110) & 7'b0011111);
        endmodule
    )";
    CHECK(compare(code, 313, 128) == (3 * 32 + 4) * 128);

    const Design design(R"(
        module top(input logic [6:0] req, input logic flag, input logic [4096:0] wide);
            logic [31:0] unknown_count, x_filter, dynamic_filter, two_filters, oversized;
            logic unknown_hot;
            assign unknown_count = $countones({req, 1'bx});
            assign unknown_hot = $onehot({1'bz, req});
            assign x_filter = $countbits(req, 1'bx);
            assign dynamic_filter = $countbits(req, flag);
            assign two_filters = $countbits(req, 1'b1, 1'b0);
            assign oversized = $countones(wide);
        endmodule
    )");
    BitModel model(*design.result.compilation);
    for (const auto* name :
         {"unknown_count", "unknown_hot", "x_filter", "dynamic_filter", "two_filters", "oversized"}) {
        CAPTURE(name);
        CHECK(readsOpaque(model.graph, model.value(design[name])));
    }
}

TEST_CASE("BitModel: random expressions match slang", "[cdc][bit_model]") {
    size_t known = 0;
    for (unsigned seed = 1; seed <= 40; ++seed) {
        Generator generator{std::mt19937(seed)};
        std::string code = ports;
        for (int k = 0; k < 25; ++k) {
            const auto name = "y" + std::to_string(k);
            code += "logic " + std::string(k % 2 ? "signed " : "") + "[" + std::to_string(3 + k % 14) + ":0] " + name +
                    "; assign " + name + " = " + generator.make(1 + k % 4) + ";\n";
        }
        known += compare(code + "endmodule\n", seed, 12);
    }
    CHECK(known > 50000);
}

TEST_CASE("BitModel: statements match slang", "[cdc][bit_model]") {
    const std::vector<std::string> bodies = {
        // Conditions, priorities, and values read back after a write.
        R"(logic [7:0] y, z; always_comb begin
            y = a; z = 8'd1;
            if (a[0]) y = b; else if (a[1]) begin y = y + 1; z = y; end else y[3:0] = b[7:4];
            if (s < t) z = z ^ y;
        end)",
        // A default before a case, a case without a default, wildcards.
        R"(logic [7:0] y, z, x; always_comb begin
            y = '0; z = a; x = 8'h5A;
            case (e) IDLE: y = a; BUSY, DONE: y = b; default: y = 8'hFF; endcase
            case (i) 3'd1: z = b; 3'd1, 3'd2: z = 8'd3; 3'd6: z[i] = 1'b0; endcase
            casez (a) 8'b1???_??1?: x = 8'd1; 8'b01??_????: x = 8'd2; 8'b001z_zz0z: x = 8'd3; endcase
            unique case (1'b1) a[7]: x[0] = b[0]; a[6]: x[1] = b[1]; default: ; endcase
        end)",
        R"(logic [3:0] y; always_comb begin
            y = 4'd0;
            case (a) inside [8'd3:8'd70]: y = 4'd1; 8'b1?1?_????: y = 4'd2; default: y = 4'd3; endcase
        end)",
        // Loops with constant bounds.
        R"(logic [7:0] y, z; logic [3:0] n; always_comb begin
            n = '0; z = a;
            for (int k = 0; k < 8; k++) y[k] = a[7 - k];
            for (int k = 0; k < 8; k += 2) if (b[k]) n = n + 4'd1; else z[k +: 2] = b[k +: 2];
        end)",
        // Loops over the elements of an array: the order matters to `n` and `x`.
        R"(function automatic logic [2:0] last(logic [0:7] x);
            foreach (x[k]) if (x[k]) return 3'(k);
            return 3'd0;
        endfunction
        logic [7:0] y; logic [3:0][2:0] z; logic [2:5][1:0] x; logic [2:0] n; logic [1:-2] m; always_comb begin
            y = a; z = w; x = v; n = last(b);
            foreach (y[k]) if (b[k]) begin y[k] = ~a[7 - k]; n = n ^ 3'(k + n[1]); end
            foreach (z[k, j]) z[k][j] = w[j][k % 3];
            foreach (x[k]) if (k > 2) x[k] = x[k - 1] ^ v[k];
            foreach (x[, j]) x[2][j] = v[3][1 - j];
            foreach (m[k]) m[k] = a[k + 2];
        end)",
        // Writes through a varying index, inside the range and past it.
        R"(logic [6:0] y; logic [3:0][2:0] z; logic [2:5][1:0] x; always_comb begin
            y = a[6:0]; z = w; x = v;
            y[i] = b[0]; y[i +: 2] = b[2:1]; y[i -: 3] = b[5:3];
            z[i[1:0]] = 3'd5; z[i[2:1]][i[1:0]] = 1'b1; x[i] = b[1:0]; x[3:4] = b[3:0];
        end)",
        // Writes to a part of what an index selects. Slang writes the next element for an inner index past the range.
        R"(typedef struct packed { logic [2:0] lo; logic [1:0][1:0] hi; logic v; } word_t;
        typedef struct { logic [3:0] f; word_t g [2]; } deep_t;
        logic [7:0] m [0:7]; logic [63:0] ms; logic [3:0][1:0][3:0] n; word_t [1:3] g; deep_t l [4]; logic [79:0] ls;
        always_comb begin
            m = '{default: a}; n = {a, b, ~a, ~b}; g = {a, b, ~a};
            for (int k = 0; k < 4; k++) begin l[k].f = a[3:0]; l[k].g = '{b, a}; end
            m[i][2:0] = b[2:0]; m[i][i[1:0] +: 4] = b[7:4]; m[a[2:0]][i] = b[3]; m[b[2:0]][i[1:0]]++;
            n[i[1:0]][i[2]][2 * i[1] +: 2] = b[1:0]; n[b[1:0]][0][2:1] = ~n[b[1:0]][0][1:0];
            g[i].hi[i[2]] = a[1:0]; g[b[1:0]].lo[i[1]] = 1'b1; {g[a[1:0]].v, n[i[1:0]][1][a[0]]} = b[7:6];
            for (int k = 0; k < 4; k++) if (b[k]) l[i[1:0]].g[i[2]].hi[k / 2][k % 2] = a[k];
            l[b[1:0]].f[1:0] = a[2:1]; l[a[1:0]].g[1] = '1; l[a[1:0]].g[1].lo[2:1] = i[1:0];
            ms = {m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7]};
            ls = {l[0].f, l[0].g[0], l[0].g[1], l[1].f, l[1].g[0], l[1].g[1], l[2].f, l[2].g[0], l[2].g[1], l[3].f, l[3].g[0], l[3].g[1]};
        end)",
        // Concatenated targets, compound assignments, steps and member writes.
        R"(logic [7:0] y, z; pair_t q; logic c; always_comb begin
            {c, y} = a + b; z = a; q = p;
            z += b; z <<= 1; z ^= y; z++; --z; z -= 8'd3; z *= 8'd3;
            q.lo = s[3:0]; q.hi[1] = c; {q.v, q.hi[0]} = i[1:0];
        end)",
        // Patterns and arrays.
        R"(loose_t m; pair_t q; logic [0:3][1:0] g; logic [3:0][1:0] h; logic [7:0] y; logic [2:0] f [0:3];
        always_comb begin
            m = '{first: a[2:0], second: b[4:0]}; q = '{hi: m.first, default: '1};
            g = '{0: 2'd1, 3: a[1:0], default: b[1:0]}; h = '{4{a[3:2]}};
            f = '{a[2:0], b[2:0], i, 3'd6}; f[1] = m.second[2:0];
            y = {f[i[1:0]], m.second[4:3], f[0]};
        end)",
        // Local variables, functions of constants and system functions.
        R"(function automatic int twice(int n); return 2 * n; endfunction
        localparam int N = twice(2);
        logic [7:0] y; logic [N-1:0] z; always_comb begin
            automatic logic [7:0] m = a ^ b;
            y = m >> 2;
            for (int k = 0; k < N; k++) begin automatic int o = N - 1 - k; z[o] = m[k]; end
            y = y | 8'($clog2(N) * $bits(z)) | 8'(2 ** i) | 8'(17 % 5);
        end)",
        // Function calls: early returns, defaults, nested and recursive calls, and a
        // static function. Slang cannot run one that reads a signal of the module.
        R"(function automatic logic [7:0] pick(logic [7:0] x, m, logic [2:0] n = 3'd2);
            if (x[n]) return x ^ 8'h0F;
            for (int k = 0; k < 8; k++) if (x[k] && m[k]) begin x = x + 8'd1; if (k > 4) return 8'(k); end
            case (n) 3'd1: return m; 3'd2, 3'd3: x = x + 8'd1; default: ; endcase
            pick = x; pick[0] = ~pick[0];
        endfunction
        function [7:0] mirror(input [7:0] x);
            integer k; begin for (k = 0; k < 8; k = k + 1) mirror[k] = x[7-k]; end
        endfunction
        function automatic logic [3:0] ones(logic [7:0] x, int n);
            return n == 0 ? 4'd0 : 4'(x[0]) + ones(x >> 1, n - 1);
        endfunction
        logic [7:0] y, z, x; logic [3:0] n; always_comb begin
            y = pick(a, b); z = mirror(pick(.n(i), .x(b), .m(a))); n = ones(a, 8);
            if (pick(y, z) > z) z += mirror(y);
        end
        assign x = mirror(a) & pick(b, a, 3'd7);)",
        // A loop step after a `return`, and indices that the same assignment writes.
        R"(function automatic logic [2:0] first(logic [7:0] x); first = 3'd0;
            for (int k = 0; k < 8; k++, first++) if (x[k]) return first;
        endfunction
        logic [2:0] n, k; logic [7:0] y; logic [3:0][2:0] z; always_comb begin
            n = first(a); k = i; y = b; {y[k], k, y[k + 3'd1]} = a[4:0];
            z = w; {z[k[1:0]][1], k} = b[3:0];
        end)",
        // Signals that are written piece by piece or read before their driver runs.
        R"(logic [7:0] c, y; logic u, z;
        assign c[0] = a[0]; assign c[4:1] = c[3:0] ^ b[4:1]; assign c[7:5] = c[6:4] & b[7:5];
        always_comb begin y = c; if (i[0]) y = ~c; end
        assign z = u; assign u = &a[2:0];)",
        // Wildcards, min:typ:max, unpacked structs, a cast to an array, and a name with a path.
        R"(typedef logic [1:0] quad_t [0:3]; logic [7:0] x, y, z, n; logic u, c;
        localparam loose_t C = '{first: 3'd3, second: 5'd9};
        localparam loose_t L [0:1] = '{C, '{second: 5'd20, first: 3'd1}}; loose_t l, m; quad_t q;
        assign u = a ==? 8'b1x0?_??0?; assign c = b !=? {4'b1x?0, 4'b??1x}; assign x = (a : b : ~a);
        always_comb begin
            l = i[0] ? C : L[1]; m = L[i[1]]; y = {l.first, l.second} ^ a;
            if (i[2]) l = '{first: b[2:0], second: m.second};
            z = {m.second, l.first} + {l.second, m.first}; q = quad_t'(a); n = {q[3], q[0], q[1], q[2]} ^ top.b;
        end)",
        // Variables of a type without x start at 0.
        R"(function automatic int ones(logic [7:0] x); int n; for (int k = 0; k < 8; k++) n += int'(x[k]); return n; endfunction
        function automatic bit [2:0] flags(logic [7:0] x); if (x[0]) flags[0] = 1'b1; if (x[3]) flags[2] = 1'b1; endfunction
        logic [3:0] y; logic [2:0] z; logic [7:0] x; always_comb begin
            automatic bit [7:0] m; automatic struct { int n; bit [1:0] p; } l;
            if (a[0]) m = b;
            if (a[1]) l.p = b[1:0];
            y = 4'(ones(a)); z = flags(b); x = m ^ 8'(l.n) ^ 8'(l.p);
        end)",
        // Blocks that write parts of one variable, and read the parts that others write.
        R"(struct packed { logic busy; logic [3:0] left; logic go; } c; logic [3:0] y, z;
        assign c.busy = a[0] ^ b[0];
        always_comb begin c.left = '0; if (c.busy) c.left = a[3:0]; end
        always_comb if (c.busy & c.left[1]) c.go = b[1]; else c.go = c.left[0];
        always_comb y[0] = a[0]; always_comb y[1] = y[0] ^ b[1]; always_comb y[3:2] = y[1:0] & b[3:2];
        assign z[0] = a[0]; always_comb for (int k = 1; k < 4; k++) z[k] = z[k - 1] ^ b[k];)",
        // The elements of arrays in `inside`, methods of an enumeration, static functions of a class.
        R"(localparam logic [7:0] KEYS [3] = '{8'd3, 8'd77, 8'h9F}, MORE [2][1] = '{'{8'd9}, '{8'd200}};
        class ops #(int W = 1); static function logic [W-1:0] inc(input logic [W-1:0] x); return x + W'(W - 7); endfunction endclass
        logic u, c; state_t x, y, z; logic [2:0] n; logic [7:0] m; logic [7:0] k [2]; always_comb begin
            k = '{b, 8'(i)}; u = a inside {KEYS, 8'd1, MORE}; c = 8'(e) inside {k};
            x = e.next(); y = e.prev(2); z = i[0] ? e.first() : e.last(); n = 3'(e.num()); m = ops#(8)::inc(a);
        end)",
    };
    for (unsigned k = 0; k < bodies.size(); ++k) {
        const auto code = ports + bodies[k] + "\nendmodule\n";
        // Slang runs the assignments once in source order: let the bits of `c` ripple.
        CHECK(compare(code, k, 200) > 500);
    }
}

// The design promises that it does not need the value of a missing branch: that value is free, but it comes from
// what the block reads. A latch can keep the value of any clock.
TEST_CASE("BitModel: unique and priority without a default", "[cdc][bit_model]") {
    const Design design(R"(
        module top (input logic [1:0] s, input logic a, b, other);
            logic by_case, by_if, by_order, by_call, at_most, assigned, plain, left_out, earlier;
            function automatic logic both(logic x, y); return x & y; endfunction
            always_comb unique case (s) 2'd0: by_case = a; 2'd1: by_case = b; 2'd2: by_case = 1'b0; endcase
            always_comb unique if (s == 0) by_if = a; else if (s == 1) by_if = b; else if (s == 2) by_if = 1'b0;
            always_comb priority case (1'b1) s == 0: by_order <= a; s == 1: by_order <= b; s == 2: by_order <= 1'b0; endcase
            struct packed { logic other, part; } c; assign c.other = ~s[0];
            always_comb unique case (s) 2'd0: c.part <= a; 2'd1: c.part <= b & ~c.other; 2'd2: c.part <= c.other & s[0]; endcase
            wire by_part = c.part, others = c.other, others_x = ~s[0];
            always_comb unique case (s) 2'd0: by_call = a; 2'd1: by_call = both(b, 1'b1); 2'd2: by_call = 1'b0; endcase
            always_comb unique0 case (s) 2'd0: at_most = a; 2'd1: at_most = b; 2'd2: at_most = 1'b0; endcase
            always_comb begin assigned = 1'b0; unique case (s) 2'd0: assigned = a; 2'd1: assigned = b; endcase end
            always_comb case (s) 2'd0: plain = a; 2'd1: plain = b; 2'd2: plain = 1'b0; endcase
            always_comb unique case (s) 2'd0: left_out = a; 2'd1: left_out = b; 2'd2: ; 2'd3: left_out = 1'b0; endcase
            always_comb begin if (a) earlier = b; unique case (s) 2'd0: earlier = a; 2'd1: earlier = b; 2'd2: earlier = a; endcase end
        endmodule)");
    BitModel model(*design.result.compilation);
    const auto& g = model.graph;
    auto bit = [&](const char* name, size_t i = 0) { return model.value(design[name])[i]; };
    for (const auto* name : {"by_case", "by_if", "by_order", "by_call", "by_part", "at_most", "assigned", "plain",
                             "left_out", "earlier"}) {
        const Bit root = bit(name);
        for (unsigned k = 0; k < 16; ++k) {
            const auto s = k % 4;
            const bool a = k & 4, b = k & 8;
            const auto values = valuesOf(g, {{{&design["s"], 0}, bool(s & 1)},
                                             {{&design["s"], 1}, bool(s & 2)},
                                             {{&design["a"], 0}, a},
                                             {{&design["b"], 0}, b}});
            const bool gap = s == (name == "left_out"sv ? 2 : 3);
            CAPTURE(name, s, a, b);
            CHECK((values[root >> 1] == Unknown) == (gap && name != "assigned"sv && !(name == "earlier"sv && a)));
            if (values[root >> 1] != Unknown && !gap)
                CHECK(bool(values[root >> 1] ^ (root & 1)) == (s == 0 ? a : s == 1 ? b : name == "earlier"sv && a));
        }
        bool latch = false;
        for (const Bit leaf : leavesOf(g, {root}))
            if (g.node(leaf).kind == BitGraph::Kind::Opaque) {
                const auto* reads = model.reads(leaf);
                if (latch |= !reads; !reads)
                    continue;
                auto from = leavesOf(g, *reads);
                from.erase(leaf);
                CAPTURE(name);
                CHECK((latch || from == std::set{bit("s"), bit("s", 1), bit("a"), bit("b")}));
            }
        CHECK(latch == (name == "plain"sv || name == "left_out"sv || name == "earlier"sv));
    }
    CHECK(bit("others") == bit("others_x"));
}

// Slang's own evaluator puts element 0 of a descending array on top here.
TEST_CASE("BitModel: patterns that name elements by index", "[cdc][bit_model]") {
    const Design design(R"(module top (input logic [1:0] a, b, c);
        localparam logic [3:0][1:0] P = '{0: 2'd1, 3: 2'd2, default: 2'd3};
        localparam logic [1:0] U [3:0] = '{0: 2'd1, 3: 2'd2, default: 2'd3};
        logic [3:0][1:0] x; logic [1:0] y [3:0]; logic [1:0] z [0:3]; byte n; logic [7:0] w, v;
        assign x = '{0: a, 3: b, default: c}; assign y = '{0: a, 3: b, default: c};
        assign z = '{0: b, 3: a, default: c}; assign w = {b, c, c, a};
        assign n = '{0: a[0], 7: b[1], 6: b[0], 1: a[1], default: c[0]}; assign v = {b, {4{c[0]}}, a};
        logic [7:0] p, u, k; assign p = {P[3], P[2], P[1], P[0]}; assign u = {U[3], U[2], U[1], U[0]};
        assign k = 8'b10_11_11_01;
    endmodule)");
    BitModel model(*design.result.compilation);
    for (const auto& [name, wanted] :
         {std::pair("x", "w"), {"y", "w"}, {"z", "w"}, {"n", "v"}, {"p", "k"}, {"u", "k"}}) {
        CAPTURE(name);
        CHECK(model.value(design[name]) == model.value(design[wanted]));
    }
}

// Slang reverses such patterns, loses the sign of an element or a result that it extends, and adds a
// bit to `t++`. The expected values are therefore written by hand.
TEST_CASE("BitModel: constants that slang misreads", "[cdc][bit_model]") {
    const Design design(R"(
        module child #(logic [3:0] P = '{1: 1'b1, default: 1'b0}, BITS = 4'b1000) (output logic ok);
            assign ok = P[0] & BITS[0];
        endmodule
        module top (input logic [3:0] d);
            localparam logic [3:0] P = '{0: 1'b1, default: 1'b0}, COPY = P;
            localparam logic [1:0][3:0] NEST = '{P, '{1: 1'b1, default: 1'b0}};
            localparam logic [3:0][1:0] MAP = '{0: 2'd2, 1: 2'd0, 2: 2'd3, 3: 2'd1};
            localparam logic signed [1:0] NEG [2] = '{-2'sd1, 2'sd1};
            function automatic logic at(logic [1:0] i);
                localparam logic [3:0] T = '{0: 1'b1, default: 1'b0}; return T[i];
            endfunction
            function automatic logic signed [1:0] minus(logic [1:0] x); return -x; endfunction
            function automatic logic inc(logic t); t++; return t; endfunction
            wire compared = P[0] == 1'b1, copied = COPY[0], nested = NEST[1][0] & NEST[0][1], called = at(2'd0);
            wire signed [3:0] element = NEG[0], result = minus(2'd1);
            wire bumped = inc(1'b1) == 1'b0, given, overridden;
            logic looped; always_comb begin looped = 1'b1; for (int i = 0; i < 4; i++) if (P[i] != (i == 0)) looped = 1'b0; end
            child #(.P('{0: 1'b1, default: 1'b0}), .BITS(P)) u_given (.ok(given));
            child u_over (.ok(overridden));
            defparam u_over.P = 4'b0001; defparam u_over.BITS = '{0: 1'b1, default: 1'b0};
            logic [3:0] f; for (genvar g = 0; g < 4; g++) assign f[MAP[g]] = d[g];
            wire [3:0] wanted = {d[2], d[0], d[3], d[1]};
        endmodule)");
    BitModel model(*design.result.compilation);
    for (const auto* name :
         {"compared", "copied", "nested", "called", "element", "result", "bumped", "given", "overridden", "looped"}) {
        CAPTURE(name);
        const auto& word = model.value(design[name]);
        CHECK(word == Word(word.size(), BitGraph::True));
    }
    CHECK(model.value(design["f"]) == model.value(design["wanted"]));
}

TEST_CASE("BitModel: a bit is named by the range of its declaration", "[cdc][bit_model]") {
    const Design d("module top; logic [0:1] v; enum logic [0:1] {A, B} e; enum logic [2:1] {C, D} f; "
                   "struct packed { logic [0:1] v; logic b; } s; logic [1:0] m [3:4]; endmodule");
    for (const auto& [name, first, second] : {std::tuple{"v", "[1]", "[0]"},
                                              {"e", "[1]", "[0]"},
                                              {"f", "[1]", "[2]"},
                                              {"s", ".b", ".v[1]"},
                                              {"m", "[4][0]", "[4][1]"}}) {
        CHECK(BitModel::selectOf(d[name], 0) == first);
        CHECK(BitModel::selectOf(d[name], 1) == second);
    }
}

// A defparam counts wherever it stands, also for the bits that something writes. Slang keeps the first of two.
TEST_CASE("BitModel: parameters that a defparam sets", "[cdc][bit_model]") {
    const Design design(R"(
        module child #(parameter A = 0, parameter B = A + 1, localparam L = B * 2)
                      (input logic [7:0] d, output logic [7:0] q);
            assign q[L] = d[7 - L];
        endmodule
        module settings; defparam top.u_far.A = 2; endmodule
        module top (input logic [7:0] d, output logic [7:0] near, far, last);
            child u_near (.d, .q(near)); defparam u_near.A = 1;
            child u_far (.d, .q(far)); settings u_settings ();
            child u_last (.d, .q(last)); defparam u_last.A = 2; defparam u_last.A = 1;
        endmodule)");
    BitModel model(*design.result.compilation);
    const auto d = model.value(design["d"]);
    for (const auto& [name, written] : {std::pair("near", 4), {"far", 6}, {"last", 4}})
        for (int i = 0; i < 8; ++i) {
            CAPTURE(name, i);
            const Bit bit = model.value(design[name])[size_t(i)];
            CHECK((i == written ? bit == d[size_t(7 - i)] : model.graph.node(bit).kind == BitGraph::Kind::Opaque));
        }
}

// IEEE 1800-2017 23.3.3.5: the part-selects go out from the right, to the rightmost dimension first. Slang has other
// bits for several dimensions, for structs, and for the arguments and pattern items inside a connection.
TEST_CASE("BitModel: connections of instance arrays", "[cdc][bit_model]") {
    const Design design(R"(
        module leaf #(parameter W = 1) (input logic [W-1:0] d, output logic [W-1:0] q); assign q = d; endmodule
        module source #(parameter W = 1) (output logic [W-1:0] q); logic [W-1:0] v; assign q = v; endmodule
        module top (input logic [11:0] d);
            typedef struct packed { logic [1:0] hi, lo; } pair_t;
            typedef struct packed { logic p, q; } two_t;
            function automatic logic low(logic x); return x; endfunction
            pair_t pair; assign pair = d[3:0];
            logic [2:0] rows [2]; assign rows = '{d[5:3], d[2:0]};
            leaf u_pair [3:0] (.d(pair), .q());
            leaf u_called [1:0] (.d(low(d[1:0])), .q());
            leaf #(2) u_item [1:0] (.d(two_t'{p: d[1:0], q: low(d[3:2])}), .q());
            leaf u_grid [1:0][2:0] (.d(d[5:0]), .q());
            leaf u_up [0:1][0:2] (.d(d[5:0]), .q());
            leaf u_parts [1:0][2:0] (.d({d[11], d[4:0]}), .q());
            leaf #(2) u_wide [1:0][2:0] (.d(d), .q());
            leaf u_rows [1:0][2:0] (.d(rows), .q());
            leaf u_one [1:0][2:0] (.d(d[7]), .q());
            if (1) begin : named logic [5:0] d; assign d = top.d[5:0]; leaf u [1:0][2:0] (.d, .q()); end
            wire [3:0] pairs = {u_pair[3].q, u_pair[2].q, u_pair[1].q, u_pair[0].q}, pairs_x = d[3:0];
            wire [1:0] called = {u_called[1].q, u_called[0].q}, called_x = {2{d[0]}};
            wire [3:0] item = {u_item[1].q, u_item[0].q}, item_x = {2{d[0], d[2]}};
            wire [5:0] grid = {u_grid[1][2].q, u_grid[1][1].q, u_grid[1][0].q, u_grid[0][2].q, u_grid[0][1].q, u_grid[0][0].q},
                       grid_x = d[5:0];
            wire [5:0] up = {u_up[0][0].q, u_up[0][1].q, u_up[0][2].q, u_up[1][0].q, u_up[1][1].q, u_up[1][2].q}, up_x = d[5:0];
            wire [2:0] parts = {u_parts[1][2].q, u_parts[1][1].q, u_parts[0][0].q}, parts_x = {d[11], d[4], d[0]};
            wire [3:0] wide = {u_wide[1][0].q, u_wide[0][2].q}, wide_x = d[7:4];
            wire [2:0] row = {u_rows[1][2].q, u_rows[1][0].q, u_rows[0][2].q}, row_x = {d[5], d[3], d[2]};
            wire [1:0] one = {u_one[1][2].q, u_one[0][0].q}, one_x = {2{d[7]}};
            wire [2:0] implicit = {named.u[1][2].q, named.u[1][0].q, named.u[0][1].q}, implicit_x = {d[5], d[3], d[1]};
            // The same for outputs.
            logic [5:0] all, all_x; pair_t join_pair; logic [3:0] joined; wire [3:0] joined_x = d[3:0]; logic left; logic [4:0] rest;
            wire [5:0] split = {left, rest}, split_x = d[5:0]; logic [2:0] lanes [2]; wire [5:0] lane = {lanes[0], lanes[1]}, lane_x = d[5:0];
            source u_all [1:0][2:0] (.q(all)); source u_join [3:0] (.q(join_pair)); assign joined = join_pair; assign all_x = d[5:0];
            source u_split [1:0][2:0] (.q({left, rest})); source u_lanes [1:0][2:0] (.q(lanes));
            logic first; logic [6:0] tail; logic [3:0] last; wire [11:0] spread = {first, tail, last}, spread_x = d;
            source #(3) u_spread [1:0][0:1] (.q({first, tail, last})); wire [11:0] at_once; leaf #(3) u_at [1:0][0:1] (.d({first, tail, last}), .q(at_once));
            wire [11:0] at_once_x = d;
            for (genvar i = 0; i < 2; i++) for (genvar j = 0; j < 2; j++) assign u_spread[i][j].v = d[(i * 2 + 1 - j) * 3 +: 3];
            for (genvar i = 0; i < 2; i++) for (genvar j = 0; j < 3; j++) begin
                assign u_all[i][j].v = d[i * 3 + j]; assign u_split[i][j].v = d[i * 3 + j]; assign u_lanes[i][j].v = d[i * 3 + j];
            end
            for (genvar i = 0; i < 4; i++) assign u_join[i].v = d[i];
        endmodule)");
    BitModel model(*design.result.compilation);
    for (const auto* name : {"pairs", "called", "item", "grid", "up", "parts", "wide", "row", "one", "implicit", "all",
                             "joined", "split", "lane", "spread", "at_once"}) {
        CAPTURE(name);
        CHECK(model.value(design[name]) == model.value(design[std::string(name) + "_x"]));
    }
}

TEST_CASE("BitModel: ports that name parts of signals", "[cdc][bit_model]") {
    const Design design(R"(
        typedef struct packed { logic [1:0] code; logic last; } item_t;
        module child (input .lo(v[3:0]), input .hi({v[7:6], one, v[4]}), input .code(item.code),
                      output .parts({one, item.code[0]}), output .middle(v[5:4]));
            logic [7:0] v; logic one; item_t item;
            assign v[5] = one; assign item.last = v[0];
        endmodule
        module joined (.both({left, right}), z); input left, right; output z; assign z = left & right; endmodule
        module top (input logic [7:0] d, output logic [1:0] parts, output logic [3:0] split, output logic both);
            child u (.lo(d[3:0]), .hi(d[7:4]), .code(d[7:6]), .parts, .middle({split[0], split[3]}));
            assign split[2:1] = '0; wire both_x = d[7] & d[2]; joined u_joined (.both({d[7], d[2]}), .z(both));
            wire [7:0] v = u.v, v_x = d; wire [2:0] item = u.item, item_x = {d[7:6], d[0]};
            wire [1:0] parts_x = {d[5], d[6]}; wire [3:0] split_x = {d[4], 2'b00, d[5]};
        endmodule)");
    BitModel model(*design.result.compilation);
    for (const auto* name : {"v", "item", "parts", "split", "both"}) {
        CAPTURE(name);
        CHECK(model.value(design[name]) == model.value(design[std::string(name) + "_x"]));
    }
}

TEST_CASE("BitModel: the value a register loads", "[cdc][bit_model]") {
    const Design design(R"(
        interface bus_if; logic [3:0] data; logic valid; modport tx (output data, valid); modport rx (input data, valid); endinterface
        interface pair_if; logic [1:0][3:0] words; modport tx (output .word(words[1])); endinterface
        module child #(int W = 4) (input logic clk, rst, input logic [W-1:0] d, output logic [W-1:0] q);
            logic [W-1:0] m;
            always_ff @(posedge clk or posedge rst) if (rst) {q, m} <= '0; else {q, m} <= {m, d};
        endmodule
        module driver (input logic clk, input logic [3:0] d, input logic en, bus_if.tx bus);
            always_ff @(posedge clk) if (en) begin bus.data <= d; bus.valid <= 1'b1; end
        endmodule
        module half (input logic clk, input logic [3:0] d, input logic en, pair_if.tx pair);
            always_ff @(posedge clk) begin if (en) pair.word <= d; pair.word[0] <= d[3]; end
        endmodule
        module top (input logic clk, rst_n, en, sel, input logic [3:0] d, input logic [1:0] i, clks,
                    output logic started = 1'b1);
            typedef enum logic [1:0] {IDLE, SEND, WAIT} state_t;
            logic [3:0] q1, n1; logic [3:0] q2, n2; logic [7:0] q3, n3; state_t q4, q4_next; logic [1:0] n4;
            logic [3:0] q5, n5, t5; logic [3:0] q6, n6; logic [3:0] q7 [0:2]; logic [3:0] n7;
            logic [3:0] q8, n8; bus_if bus (); logic [3:0] n9; logic [3:0] q10 = 4'd9; logic [3:0] n10;
            logic [3:0] q11, n11; logic [3:0] q12, n12; logic clear; logic [3:0] q13, n13;
            struct packed { logic clk; logic [1:0] run, stop; } side [0:1];
            always_ff @(posedge clk or negedge rst_n) if (!rst_n) q1 <= 4'd5; else if (en) q1 <= d;
            assign n1 = !rst_n ? 4'd5 : en ? d : q1;
            always @(posedge clk) begin if (sel) q2 <= d; q2[0] <= en; end
            assign n2 = {sel ? d[3:1] : q2[3:1], en};
            always_ff @(negedge clk) q3[i +: 2] <= d[1:0];
            always_comb begin n3 = q3; n3[i +: 2] = d[1:0]; end
            always_comb begin
                q4_next = q4;
                unique case (q4) IDLE: if (en) q4_next = SEND; SEND: q4_next = WAIT; default: if (sel) q4_next = IDLE; endcase
            end
            always_ff @(posedge clk or negedge rst_n) if (!rst_n) q4 <= IDLE; else q4 <= q4_next;
            assign n4 = !rst_n ? 2'd0 : q4 == 2'd0 ? {1'b0, en} : q4 == 2'd1 ? 2'd2 : sel ? 2'd0 : q4;
            event sent;
            always_ff @(posedge clk) begin t5 = d ^ q1; if (en) t5 = t5 + 1; q5 <= t5; -> sent; end
            assign n5 = (d ^ q1) + {3'd0, en};
            always_ff @(posedge clk iff en) q6 <= d;
            assign n6 = en ? d : q6;
            for (genvar g = 0; g < 3; g++) begin : lanes
                always_ff @(posedge clk) if (i == g) q7[g] <= d;
            end
            assign n7 = i == 1 ? d : q7[1];
            child u_child (.clk, .rst(~rst_n), .d(d & {4{en}}), .q(q8));
            assign n8 = rst_n ? u_child.m : 4'd0;
            driver u_driver (.clk, .d, .en, .bus);
            assign n9 = en ? d : bus.data;
            pair_if pair (); half u_half (.clk, .d, .en, .pair); logic [3:0] n17;
            assign n17 = {en ? d[3:1] : pair.words[1][3:1], d[3]};
            initial q10[1:0] = 2'b10;
            always_ff @(posedge clk) q10 <= q10 + 4'd1;
            assign n10 = q10 + 4'd1;
            function automatic logic [3:0] load(logic [3:0] old); if (en && sel) return d; return old; endfunction
            always_ff @(posedge clk) q11 <= load(q11);
            assign n11 = en && sel ? d : q11;
            always_ff @(posedge clk) clear <= sel;
            always_ff @(posedge clk iff en or posedge clear) if (clear) q12 <= 4'd3; else q12 <= d;
            assign n12 = clear ? 4'd3 : en ? d : q12;
            assign side[1] = {clk, rst_n, 1'b1, clear, 1'b0};
            for (genvar g = 1; g < 2; g++) begin : sides
                always_ff @(posedge side[g].clk or negedge side[g].run[1] or posedge (|side[g].stop))
                    if (side[g].run != 2'b11) q13 <= 4'd6; else if (side[g].stop[1]) q13 <= 4'd7; else q13 <= d;
            end
            assign n13 = !rst_n ? 4'd6 : clear ? 4'd7 : d;
            // The block tests its reset under another name.
            logic [3:0] q19, n19; wire off = !rst_n;
            always_ff @(posedge clk or negedge rst_n) if (off) q19 <= 4'd8; else q19 <= d;
            assign n19 = !rst_n ? 4'd8 : d;
            // Parts of the words of a memory.
            logic [7:0] q20 [0:3]; logic [31:0] n20; logic [1:0] at;
            always_ff @(posedge clk) begin
                at = d[1:0]; if (en) q20[i][4 * sel +: 4] <= d; q20[at][7] <= sel; at = i; q20[~at][1:0] <= q20[at][3:2];
            end
            always_comb begin
                n20 = {q20[0], q20[1], q20[2], q20[3]}; if (en) n20[8 * (3 - i) + 4 * sel +: 4] = d;
                n20[8 * (3 - d[1:0]) + 7] = sel; n20[8 * i +: 2] = q20[i][3:2];
            end
            // Three blocks write a register, two of them in loops.
            logic [7:0] q18, n18;
            always_ff @(posedge clk) begin q18[0] <= d[0]; for (int k = 4; k < 8; k += 2) q18[k] <= d[k / 2]; end
            always_ff @(posedge clk) if (en) for (int k = 1; k < 8; k += 2) q18[k] <= d[k / 2];
            always_ff @(posedge clk) q18[2] <= sel;
            assign n18 = {en ? d[3] : q18[7], d[3], en ? d[2] : q18[5], d[2], en ? d[1] : q18[3], sel, en ? d[0] : q18[1], d[0]};
            // Clock gates: one, one behind it, and one for falling edges.
            logic held, inner, high; logic [3:0] q14, n14, q15, n15, q16, n16;
            always_latch if (clk == 1'b0) held <= en | sel;
            wire gclk = held & clk;
            always_ff @(posedge gclk or negedge rst_n) if (!rst_n) q14 <= 4'd9; else q14 <= d;
            assign n14 = !rst_n ? 4'd9 : en | sel ? d : q14;
            always_latch if (!gclk) inner = d[0] ^ q15[0];
            always_ff @(posedge (gclk & inner)) q15 <= ~d;
            assign n15 = (en | sel) & (d[0] ^ q15[0]) ? ~d : q15;
            always_latch if (clk) high = ~en;
            always_ff @(negedge (clk | high)) q16 <= d;
            assign n16 = en ? d : q16;
            // Not gates: without a latch, with one that follows its enable while the clock is high, and the
            // falling edge, which depends on the enable before the last rising one.
            logic follows, no_latch, wrong_latch, wrong_edge;
            always_ff @(posedge (clk & en)) no_latch <= d[0];
            always_latch if (clk) follows = en;
            always_ff @(posedge (clk & follows)) wrong_latch <= d[0];
            always_ff @(negedge gclk) wrong_edge <= d[0];
            always_ff @(posedge clk) started <= d[0];
            // A final block gives no start value and does not drive.
            logic ended; always_ff @(posedge clk) ended <= d[0]; final ended = 1'b0;
            typedef enum logic {CORE, BUS} which_t; logic by_name; always_ff @(posedge clks[BUS]) by_name <= d[0];
        endmodule)");
    BitModel model(*design.result.compilation);
    auto& g = model.graph;
    std::map<std::string, Word> registers, nexts;
    for (const auto* name :
         {"q1", "q2", "q3", "q4", "q5", "q6", "q8", "q10", "q11", "q12", "q13", "q14", "q15", "q16", "q18", "q19"})
        registers[name] = model.value(design[name]);
    const auto lanes = model.value(design["q7"]);
    REQUIRE(lanes.size() == 12);
    registers["q7"] = Word(lanes.begin() + 4, lanes.begin() + 8);
    registers["q9"] =
        model.value(design.result.compilation->getRoot().lookupName<slang::ast::VariableSymbol>("top.bus.data"));
    registers["q20"] = model.value(design["q20"]);
    const auto words =
        model.value(design.result.compilation->getRoot().lookupName<slang::ast::VariableSymbol>("top.pair.words"));
    REQUIRE(words.size() == 8);
    registers["q17"] = Word(words.begin() + 4, words.end());
    REQUIRE(registers.size() == 20);
    for (const auto& [name, word] : registers)
        nexts[name] = model.value(design["n" + name.substr(1)]);
    // Resolve every register first: a value depends on the size of the graph.
    for (const auto& [name, word] : registers)
        for (const Bit bit : word) {
            CAPTURE(name);
            REQUIRE(g.node(bit).kind == BitGraph::Kind::Register);
            model.next(bit);
        }
    std::mt19937 random(7);
    for (int round = 0; round < 300; ++round) {
        Assignment leaves;
        for (Bit x = 2; x < g.size() * 2; x += 2)
            if (const auto kind = g.node(x).kind; kind == BitGraph::Kind::Register || kind == BitGraph::Kind::Input)
                leaves[{g.leafOf(x).symbol, g.leafOf(x).bit}] = random() & 1;
        const auto values = valuesOf(g, leaves);
        auto get = [&](Bit x) { return values[x >> 1] == Unknown ? 2 : int(values[x >> 1] ^ char(x & 1)); };
        for (const auto& [name, word] : registers)
            for (size_t i = 0; i < word.size(); ++i) {
                CAPTURE(name, i, round);
                REQUIRE(get(nexts[name][i]) != 2);
                REQUIRE(get(model.next(word[i])) == get(nexts[name][i]));
            }
    }

    const Bit clk = model.value(design["clk"])[0], rst_n = model.value(design["rst_n"])[0];
    CHECK(model.clocking(registers["q1"][0]).edge == clk);
    CHECK(model.clocking(registers["q1"][0]).controls == Word{BitGraph::invert(rst_n)});
    CHECK(model.clocking(registers["q3"][0]).edge == BitGraph::invert(clk));
    CHECK(model.clocking(registers["q8"][0]).edge == clk);
    CHECK(model.clocking(registers["q8"][0]).controls == Word{BitGraph::invert(rst_n)});
    CHECK(model.clocking(registers["q9"][0]).edge == clk);
    // Its clock and its asynchronous controls are bits of one variable.
    CHECK(model.clocking(registers["q13"][0]).edge == clk);
    CHECK(model.clocking(registers["q13"][0]).controls ==
          Word{BitGraph::invert(rst_n), model.value(design["clear"])[0]});
    CHECK(model.clocking(registers["q19"][0]).edge == clk);
    CHECK(model.clocking(registers["q19"][0]).controls == Word{BitGraph::invert(rst_n)});
    // A clock gate is not a clock of its own.
    for (const auto& [name, edge, gates] : {std::tuple("q1", clk, 0), std::tuple("q14", clk, 1),
                                            std::tuple("q15", clk, 2), std::tuple("q16", BitGraph::invert(clk), 1)}) {
        CAPTURE(name);
        CHECK(model.clocking(registers[name][0]).edge == edge);
        CHECK(model.clocking(registers[name][0]).latches.size() == size_t(gates));
        CHECK((model.clocking(registers[name][0]).gate == BitGraph::True) == !gates);
        CHECK(model.ungated(registers[name][0]) != registers[name][0]);
    }
    for (const auto* name : {"no_latch", "wrong_latch", "wrong_edge"}) {
        CAPTURE(name);
        const auto& clocking = model.clocking(model.value(design[name])[0]);
        CHECK(clocking.edge >> 1 != clk >> 1);
        CHECK(clocking.latches.empty());
    }
    for (const auto& [name, word] : registers)
        CHECK(model.clocking(word[0]).problem == nullptr);
    CHECK(model.initial(registers["q10"][0]) == false);
    CHECK(model.initial(registers["q10"][1]) == true);
    CHECK(model.initial(registers["q10"][3]) == true);
    CHECK(!model.initial(registers["q1"][0]));
    CHECK(model.initial(model.value(design["started"])[0]) == true);
    REQUIRE(g.node(model.value(design["ended"])[0]).kind == BitGraph::Kind::Register);
    CHECK(!model.initial(model.value(design["ended"])[0]));
    CHECK(model.clocking(model.value(design["by_name"])[0]).edge == model.value(design["clks"])[1]);
}

TEST_CASE("BitModel: the bit that a register copies", "[cdc][bit_model]") {
    const Design design(R"(
        module top (input logic clk, en, set, input logic [2:0] d);
            logic [2:0] from;
            logic [7:0] to;
            always_ff @(posedge clk) begin
                from <= d;
                to[0] <= from[1];
                to[1] <= !from[2];
                if (en) to[2] <= from[0];
                if (set) to[3] <= 1; else to[3] <= from[2];
                if (from[0]) to[4] <= from[1];
                to[5] <= en ? from[0] : from[1];
                to[6] <= from[0] && from[1];
                to[7] <= en;
            end
        endmodule)");
    BitModel model(*design.result.compilation);
    Effort effort{MaxGrayEffort, false};
    CHECK(copiesOf(model, model.value(design["from"]), model.value(design["to"]), effort) ==
          std::vector{1, 2, 0, 2, 1, -1, -1, -2});
}

TEST_CASE("BitModel: an ordered function updates the state seen by the next reader", "[cdc][bit_model]") {
    const Design design(R"(
        module top(input logic [1:0] d);
            logic hidden, from_g, called_hidden, old, current;
            function automatic logic g(logic x); hidden = x; return x; endfunction
            function automatic logic f3(logic x); return hidden ^ x; endfunction
            function automatic logic swap(logic x); swap = hidden; hidden = x; endfunction
            always_comb begin
                hidden = 1'b0;
                from_g = g(d[0]);
                called_hidden = f3(d[0]);
                old = swap(d[1]);
                current = f3(d[0]);
            end
        endmodule)");
    BitModel model(*design.result.compilation);
    const auto a = model.value(design["from_g"])[0];
    const auto b = model.value(design["called_hidden"])[0];
    const auto old = model.value(design["old"])[0];
    const auto current = model.value(design["current"])[0];
    const auto saved = model.value(design["hidden"])[0];
    const auto* d = &design["d"];
    for (bool x : {false, true}) {
        for (bool y : {false, true}) {
            CAPTURE(x, y);
            const auto values = valuesOf(model.graph, {{{d, 0}, x}, {{d, 1}, y}});
            auto read = [&](Bit bit) { return int(values[bit >> 1]) ^ int(bit & 1); };
            CHECK(read(a) == x);
            CHECK(read(b) == 0);
            CHECK(read(old) == x);
            CHECK(read(current) == (x ^ y));
            CHECK(read(saved) == y);
        }
    }
}

TEST_CASE("BitModel: conditional function effects preserve the caller default on an untaken arm", "[cdc][bit_model]") {
    for (const auto* prior : {"1'b0", "d[1]"}) {
        const Design design(std::string(R"(
            module top(input logic [1:0] d, input logic en);
                logic hidden, from_g, called_hidden;
                function automatic logic g(logic x); if (en) hidden = x; return x; endfunction
                function automatic logic f3(logic x); return hidden ^ x; endfunction
                always_comb begin called_hidden = f3(d[0]); end
                always_comb begin hidden = )") +
                            prior + R"(; from_g = g(d[0]); end
            endmodule)");
        BitModel model(*design.result.compilation);
        const auto hidden = model.value(design["hidden"])[0];
        const auto returned = model.value(design["from_g"])[0];
        const auto observed = model.value(design["called_hidden"])[0];
        const auto* d = &design["d"];
        const auto* en = &design["en"];
        for (unsigned i = 0; i < 8; ++i) {
            CAPTURE(prior, i);
            const bool x = i & 1, y = i & 2, take = i & 4;
            const auto values = valuesOf(model.graph, {{{d, 0}, x}, {{d, 1}, y}, {{en, 0}, take}});
            auto read = [&](Bit bit) { return int(values[bit >> 1]) ^ int(bit & 1); };
            const bool saved = take ? x : prior == "d[1]"sv && y;
            CHECK(read(hidden) == saved);
            CHECK(read(returned) == x);
            CHECK(read(observed) == (saved ^ x));
        }
    }
}

TEST_CASE("BitModel: whole-variable task references update the caller register", "[cdc][bit_model][task_ref]") {
    std::ifstream rtl(SOURCE_DIR "/bench/cdc_structural/tasks/bindings/references/counter.sv");
    REQUIRE(rtl.good());
    const Design design(std::string(std::istreambuf_iterator<char>(rtl), {}));
    BitModel model(*design.result.compilation);
    const auto q = model.value(design["by_ref"]);
    const Bit clk = model.value(design["clk"])[0], en = model.value(design["en"])[0];
    REQUIRE(q.size() == 3);
    Word next;
    for (const auto bit : q) {
        REQUIRE(model.graph.node(bit).kind == BitGraph::Kind::Register);
        CHECK(model.clocking(bit).edge == clk);
        CHECK(model.clocking(bit).controls == Word{BitGraph::invert(en)});
        next.push_back(model.next(bit));
    }
    for (unsigned state = 0; state < 8; ++state) {
        for (bool enabled : {false, true}) {
            Assignment leaves;
            leaves[{&design["en"], 0}] = enabled;
            for (uint32_t i = 0; i < q.size(); ++i)
                leaves[{&design["by_ref"], i}] = (state >> i) & 1;
            const auto values = valuesOf(model.graph, leaves);
            for (uint32_t i = 0; i < next.size(); ++i) {
                CAPTURE(state, enabled, i);
                const auto value = values[next[i] >> 1];
                REQUIRE(value != Unknown);
                CHECK((value ^ int(next[i] & 1)) == int(enabled && (((state + 1) >> i) & 1)));
            }
        }
    }
}

TEST_CASE("BitModel: what is not modelled can take any value", "[cdc][bit_model]") {
    const Design design(R"(
        primitive udp (output o, input a, b); table 0 0 : 0; 1 1 : 1; endtable endprimitive
        module pads (inout wire io); endmodule
        module halves (input .both({left, right}), output logic z);
            logic left = 1'b0, right = 1'b0; assign z = left & right;
        endmodule
        module top (input logic clk, clk2, en, input logic [3:0] d, inout wire pad);
            logic latch, partial, twice, forked, waited, looped, self, tasked, hidden, stepped, mixed, never, real_cmp, idx;
            logic called_loop, called_kept, called_hidden, called_endless, called_out, unset; logic [1:0] spare;
            logic called_index, called_step, called_assign, called_inner, declared, kept_call;
            logic in_list, gated, ordered, tied = 1'b0, effect_net = 1'b0, effect_port = 1'b0;
            logic [2:0] by_ref; int seed; logic seeded; logic [3:0] overlap;
            wire multi, gate, prim, io, alias_a, alias_b, sw; logic [1:0] both_edges, two_clocks, forced;
            logic [2:0] few;
            always_latch if (en) latch = d[0];
            always_comb if (en) partial = d[0];
            always @(posedge clk) twice <= d[0];
            always @(posedge clk2) twice <= d[1];
            always @(posedge clk) for (int k = 0; k < 2; k++) overlap[k] <= d[k];
            always @(posedge clk) for (int k = 1; k < 4; k++) overlap[k] <= d[k];
            always @* begin fork forked = d[0]; join end
            always @(posedge clk) begin waited <= d[0]; @(posedge clk) waited <= d[1]; end
            always_comb begin looped = 1'b0; while (looped != d[0]) looped = d[0]; end
            logic counted; always_comb begin counted = 1'b0; for (int k = 0; k < 5000; k++) counted ^= d[0]; end
            assign self = self ^ d[0];
            function automatic logic f1(logic x); while (x != d[1]) x = d[1]; return x; endfunction
            assign called_loop = f1(d[0]);
            function logic f2(logic x); static logic old = 1'b0; f2 = old; old = x; endfunction
            assign called_kept = f2(d[0]);
            function automatic logic f3(logic x); return hidden ^ x; endfunction
            always_comb begin called_hidden = f3(d[0]); end
            function automatic logic f4(logic x); return x ? f4(d[1]) : d[2]; endfunction
            assign called_endless = f4(d[0]);
            function automatic logic f5(output logic y, input logic x); y = x; return x; endfunction
            always_comb called_out = f5(spare[0], d[0]);
            function automatic logic f6(logic x); if (x) return 1'b1; endfunction
            assign unset = f6(d[0]);
            // Writes inside an expression to the variables of a function.
            function automatic logic f7(logic [3:0] x); logic [3:0] w; int k; k = 0; w = '0;
                for (int i = 0; i < 4; i++) if (x[i]) w[k++] = 1'b1; return k == 3; endfunction
            assign called_index = f7(d);
            function automatic logic [3:0] f8(logic [3:0] n); logic [3:0] old; old = n++; return n; endfunction
            assign called_step = f8(d) == 4'd3;
            function automatic logic f9(logic [3:0] x); logic [3:0] n; n = '0;
                for (int i = 0; i < 4; i++) if (x[i] && (n = n + 4'd1) == 4'd9) n = '0; return n == 4'd3; endfunction
            assign called_assign = f9(d);
            function automatic logic f10(logic x); logic inner; inner = 1'b0; void'(f5(inner, x)); return inner; endfunction
            assign called_inner = f10(d[0]);
            // The same in a declaration, a net, a connection, and through references.
            always_comb begin declared = 1'b0; if (en) begin automatic logic ok = f5(declared, d[0]); end end
            function automatic logic f11(logic x); effect_net = x; return x; endfunction
            wire from_f11 = f11(d[0]);
            function automatic logic f12(logic x); effect_port = x; return x; endfunction
            halves u_effect (.both({2{f12(d[0])}}), .z());
            // Updating a selected bit of the reference still needs a partial store.
            task automatic up(ref logic [2:0] x); x[d[1:0]] = ~x[d[1:0]]; endtask
            always @(posedge clk or negedge en) if (!en) by_ref = '0; else up(by_ref);
            logic order [0:1]; always_comb begin order[0] = d[0]; order[1] = 1'b0; order.reverse(); ordered = order[1]; end
            always @(posedge clk) begin seed = 1; seeded <= $random(seed) > 0; end
            // slang would start the variable anew for every call.
            function logic f13(); static bit [1:0] n; n = n + 1'b1; return n == 2'd3; endfunction
            always_comb kept_call = f13();
            localparam logic [1:0] KEYS [2] = '{2'd1, 2'd2};
            assign in_list = d inside {KEYS};
            always @(d[0] iff en) gated = d[0];
            task set(input logic x); tasked <= x; return; endtask
            always_ff @(posedge clk) set(d[0]);
            // Multiple writes in one arm cannot be collapsed to a single choice.
            function automatic logic g(logic x);
                if (en) begin hidden = x; hidden = hidden ^ d[1]; end
                return x;
            endfunction
            logic from_g; always_comb begin hidden = 1'b0; from_g = g(d[0]); end
            logic [3:0] count; always_ff @(posedge clk) stepped <= count++ == 4'd3;
            always_ff @(posedge clk) begin mixed = d[0]; if (en) mixed <= d[1]; end
            assign real_cmp = $itor(d) > 2.5;
            assign few = 3'b101; assign idx = few[d[1:0]];
            // Tools disagree on whether an unsigned index that wrapped below 0 is out of range.
            logic [0:-2] below; always_comb begin below = '0; for (int unsigned k = 1; k < 2; k++) below[k - 3] = d[0]; end
            logic [3:0] partly; always_comb begin partly = '0; partly[d[2:0] - 1 +: 2] = d[1:0]; end
            assign multi = d[0]; assign multi = d[1];
            assign (weak0, weak1) gate = d[0]; bufif1 (gate, d[1], en);
            udp u_prim (prim, d[0], d[1]);
            pads u_pads (io); assign io = d[0];
            alias alias_a = alias_b; assign alias_b = d[0];
            tran (sw, pad);
            always_ff @(edge clk) both_edges <= d[1:0];
            // An event is not a level, and neither is what an always_ff waits for.
            event tick; always @(posedge clk) -> tick;
            logic by_event, by_either, by_block, by_change; clocking cb @(posedge clk); endclocking
            always @(tick) by_event <= d[0]; always @(tick or en) by_either <= d[0]; always @(cb) by_block <= d[0];
            always_ff @(clk) by_change <= d[0];
            always_ff @(posedge clk, posedge clk2) two_clocks <= d[1:0];
            always_ff @(posedge clk) forced <= d[1:0];
            initial force forced = 2'b00;
            // An initial block that writes later than at the start.
            logic by_delay = 1'b0, by_wait = 1'b0, by_assign = 1'b0, by_task = 1'b0, at_once = 1'b0;
            always_ff @(posedge clk) {by_delay, by_wait, by_assign, by_task, at_once} <= {5{d[0]}};
            task set_late; #1 by_task = 1'b1; endtask
            initial #100 by_delay = 1'b1; initial begin wait (en); by_wait = 1'b1; end
            initial by_assign = #1 1'b1; initial set_late(); initial at_once = 1'b1;
        endmodule)");
    BitModel model(*design.result.compilation);
    auto kind = [&](std::string_view name) { return model.graph.node(model.value(design[name])[0]).kind; };
    for (const auto* name :
         {"latch",          "partial",    "twice",      "forked",      "looped",       "self",        "hidden",
          "never",          "real_cmp",   "idx",        "multi",       "gate",         "prim",        "io",
          "alias_a",        "alias_b",    "sw",         "pad",         "called_loop",  "called_kept", "called_hidden",
          "called_endless", "called_out", "spare",      "unset",       "called_index", "called_step", "called_assign",
          "called_inner",   "declared",   "effect_net", "effect_port", "ordered",      "kept_call",   "tied",
          "in_list",        "below",      "partly"}) {
        CAPTURE(name);
        REQUIRE(!model.value(design[name]).empty());
        CHECK(readsOpaque(model.graph, model.value(design[name])));
    }
    CHECK(model.graph.leafOf(model.value(design["counted"])[0]).what == "a loop with more than 4096 iterations"sv);
    for (const auto* name : {"by_delay", "by_wait", "by_assign", "by_task", "at_once"}) {
        CAPTURE(name);
        REQUIRE(kind(name) == BitGraph::Kind::Register);
        const Bit bit = model.value(design[name])[0];
        const bool late = name != "at_once"sv;
        CHECK(model.startsLate(bit) == late);
        CHECK(model.initial(bit) == (late ? std::nullopt : std::optional(true)));
    }
    // Two blocks write bit 1 in loops, and one each of the others.
    for (const auto bit : {0, 1, 2, 3}) {
        CAPTURE(bit);
        CHECK((model.graph.node(model.value(design["overlap"])[bit]).kind == BitGraph::Kind::Opaque) == (bit == 1));
    }
    for (const auto* name : {"waited", "tasked", "count", "stepped", "mixed", "by_ref", "seed"}) {
        CAPTURE(name);
        REQUIRE(kind(name) == BitGraph::Kind::Register);
        CHECK(readsOpaque(model.graph, {model.next(model.value(design[name])[0])}));
    }
    for (const auto* name : {"both_edges", "two_clocks", "gated", "by_event", "by_either", "by_block", "by_change"}) {
        CAPTURE(name);
        REQUIRE(kind(name) == BitGraph::Kind::Register);
        CHECK(model.clocking(model.value(design[name])[0]).problem);
    }
}

TEST_CASE("BitModel: long chains of signals", "[cdc][bit_model]") {
    const Design design(R"(
        module top (input logic [2999:0] d, output logic q);
            for (genvar k = 0; k < 3000; k++) begin : stage
                logic c;
                if (k == 0) assign c = d[0]; else assign c = stage[k - 1].c ^ d[k];
            end
            assign q = stage[2999].c;
        endmodule)");
    BitModel model(*design.result.compilation);
    const auto q = model.value(design["q"]);
    REQUIRE(q.size() == 1);
    Assignment leaves;
    bool parity = false;
    for (uint32_t i = 0; i < 3000; ++i) {
        leaves[{&design["d"], i}] = i % 3 == 0;
        parity ^= i % 3 == 0;
    }
    CHECK(valuesOf(model.graph, leaves)[q[0] >> 1] == char(parity ^ bool(q[0] & 1)));
}

static void checkArithmeticChain(const Design& design, std::string_view output, const auto& reference) {
    BitModel model(*design.result.compilation);
    const auto q = model.value(design[output]);
    REQUIRE(q.size() == 4);
    const auto& a = design["a"];
    const auto& b = design["b"];
    for (unsigned pair = 0; pair < 256; ++pair) {
        CAPTURE(pair);
        Assignment leaves;
        for (unsigned i = 0; i < 4; ++i) {
            leaves[{&a, i}] = (pair >> i) & 1;
            leaves[{&b, i}] = (pair >> (i + 4)) & 1;
        }
        const auto values = valuesOf(model.graph, leaves);
        const unsigned expected = reference(pair & 15, pair >> 4);
        for (unsigned i = 0; i < 4; ++i)
            CHECK((values[q[i] >> 1] ^ (q[i] & 1)) == ((expected >> i) & 1));
    }
}

TEST_CASE("BitModel: long mixed arithmetic keeps left-to-right evaluation", "[cdc][bit_model][deep_binary]") {
    constexpr unsigned groups = 801;
    std::string code = "module top(input logic [3:0] a, b, output wire [3:0] q); assign q = a";
    for (unsigned i = 0; i < groups; ++i)
        code += " - b + b - b";
    const Design design(code + "; endmodule");
    checkArithmeticChain(design, "q", [](unsigned a, unsigned b) { return a - groups * b; });
}

TEST_CASE("BitModel: right-nested subtraction keeps its operand order across wires", "[cdc][bit_model][deep_right]") {
    constexpr int stages = 13, terms = 161;
    std::ostringstream code;
    code << "module top(input logic [3:0] a, b); wire [3:0] v0 = a;\n";
    for (int stage = 1; stage <= stages; ++stage) {
        code << "wire [3:0] v" << stage << " = ";
        for (int i = 0; i < terms; ++i)
            code << (i % 2 ? "a + (" : "b - (");
        code << "v" << stage - 1 << std::string(terms, ')') << ";\n";
    }
    const Design design(code.str() + "endmodule");
    checkArithmeticChain(design, "v" + std::to_string(stages), [](unsigned a, unsigned b) {
        unsigned expected = a;
        for (int stage = 0; stage < stages; ++stage)
            for (int i = terms - 1; i >= 0; --i)
                expected = i % 2 ? a + expected : b - expected;
        return expected;
    });
}

TEST_CASE("BitModel: deep and large logic", "[cdc][bit_model]") {
    // Every term and every arm nests in the one before. Each signal reads the one before.
    constexpr int Signals = 20, Parts = 600;
    std::ostringstream code;
    code << "module top (input logic [1:0] e, input logic [1023:0] d, output logic q); logic a0, b0;\n"
            "assign a0 = d[0]; assign b0 = d[0];\n";
    for (int k = 1; k <= Signals; ++k) {
        code << "logic a" << k << ", b" << k << "; assign a" << k << " = a" << k - 1;
        for (int i = 0; i < Parts; ++i)
            code << " ^ e[" << i % 2 << "]";
        code << ";\nalways_comb ";
        for (int i = 0; i < Parts; ++i)
            code << "if (e == " << i % 3 << ") b" << k << " = d[" << i % 3 << "]; else ";
        code << "b" << k << " = b" << k - 1 << ";\n";
    }
    // Two loops that fit because each block has a limit of its own, and one that is too long although
    // neither of its levels is.
    code << R"(
        logic first, second, endless, after;
        always_comb begin
            first = 1'b0;
            for (int i = 0; i < 300; i++) for (int j = 0; j < 300; j++) first ^= d[j];
        end
        always_comb begin
            second = first;
            for (int i = 0; i < 300; i++) for (int j = 0; j < 300; j++) second ^= d[j];
        end
        always_comb begin
            endless = 1'b0;
            for (int i = 0; i < 2000; i++) for (int j = 0; j < 2000; j++) endless ^= d[j % 1024];
        end
        assign after = d[5];
    endmodule)";
    const Design design(code.str());
    BitModel model(*design.result.compilation);
    const auto a = model.value(design["a" + std::to_string(Signals)]);
    const auto b = model.value(design["b" + std::to_string(Signals)]);
    REQUIRE((a.size() == 1 && b.size() == 1));
    for (unsigned bits = 0; bits < 32; ++bits) {
        Assignment leaves;
        for (uint32_t i = 0; i < 5; ++i)
            leaves[{&design[i < 2 ? "e" : "d"], i < 2 ? i : i - 2}] = bits >> i & 1;
        const auto values = valuesOf(model.graph, leaves);
        const unsigned e = bits & 3, d = bits >> 2;
        CAPTURE(e, d);
        CHECK((values[a[0] >> 1] ^ char(a[0] & 1)) == char(d & 1));
        CHECK((values[b[0] >> 1] ^ char(b[0] & 1)) == char(d >> (e % 3) & 1));
    }
    for (const auto& [name, opaque] : {std::pair{"second", false}, {"endless", true}, {"after", false}}) {
        CAPTURE(name);
        CHECK(readsOpaque(model.graph, model.value(design[name])) == opaque);
    }
}
