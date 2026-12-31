#pragma once

// Decides whether a payload register can change too close to the clock edge at
// which another clock domain captures it.
//
// Every clock may tick at any time, whatever its period. A capture is bad when
// the payload changed after the previous edge of the capturing clock. A register
// that samples another clock's register whose last edge changed it gets the old
// or the new value, separately for each reader, which covers simultaneous edges
// and metastability.

#include "bit_model.h"
#include "hold_schedule.h"
#include "sv-cdccheck/types.h"

#include <functional>
#include <map>

namespace sv_cdccheck {

struct HoldRetryPlan {
    size_t steps = 0;   // per row in the next pass
    size_t reserve = 0; // shared by the rows that still hit the limit
};
HoldRetryPlan holdRetryEffort(size_t total, size_t pending, size_t maxSteps = DefaultHoldMaxSteps);
size_t holdExtraEffort(size_t extraSteps, size_t pending, size_t previous, size_t maxSteps = DefaultHoldMaxSteps);

struct HoldQuery {
    Word payload; // the launching flop
    Word capture; // the capturing flop
    int sync_stages = 2;
    size_t max_steps = DefaultHoldMaxSteps;
    size_t effort = max_steps; // share assigned to this attempt
    /// Whether a bit of a top-level input is named or declared as a reset that is active at this level.
    std::function<bool(const slang::ast::ValueSymbol&, uint32_t, bool)> is_reset;
    /// Whether it is named as a test pin, which is inactive while the design works.
    std::function<bool(const slang::ast::ValueSymbol&, uint32_t)> is_test;
    /// Whether it is a clock.
    std::function<bool(const slang::ast::ValueSymbol&, uint32_t)> is_clock;
    using Block = slang::ast::ProceduralBlockSymbol;
    /// Declared launch clock for an input on the reader's sampling edge, or empty.
    std::function<std::string(const slang::ast::ValueSymbol&, const Block&)> local_input_clock;
    /// Whether two always blocks run on clocks that are timed against each other.
    std::function<bool(const Block&, const Block&)> synchronous;
    /// Timing between the actual clock roots can be hidden by inferred gates.
    std::function<bool(const Block&, const BitGraph::Leaf&, const Block&, const BitGraph::Leaf&)> timed_roots;
    /// Whether the clocks of two always blocks are declared to tick together.
    std::function<bool(const Block&, const Block&)> same_clock;
    /// Whether the declared timing permits a gate to pass every edge of its source.
    std::function<bool(const Block&, const Block&)> may_open_gate;
    /// SGDC-declared internal reset bits (active during reset, inactive while running).
    struct DeclaredReset {
        Bit bit = 0;
        bool active_high = false;
        bool synchronous = false;
        std::string name;
    };
    /// SGDC set_case_analysis bits not already bound at scalar ValueSymbol granularity in BitModel.
    struct CaseAssumption {
        Bit bit = 0;
        bool high = false;
        std::string name;
    };
    // Evaluate the original asynchronous control and load before operating mode folding.
    std::function<BitModel&()> original_model;
    std::function<const std::map<uint32_t, bool>&()> original_inputs;
    std::function<const Word&(const std::string&)> original_reset;
    std::vector<DeclaredReset> declared_resets;
    std::vector<CaseAssumption> case_assumptions;
    /// Record SGDC usage only when every bit of this auxiliary transfer is covered.
    std::function<bool(const BitGraph&, const Word&, bool record)> is_quasi_static;
    bool collect_order = false;
    std::optional<HoldSchedule> schedule;
    bool collect_waveform = false;
    bool classify_direct = false;         // only for structural findings without a claimed hold
    bool diagnose_direct = false;         // explicit diagnostic on an otherwise skipped direct copy
    size_t max_depth = 4096;              // main reachability rings and startup replay
    size_t bdd_nodes = size_t(1) << 20;   // per diagram, including the terminal
    const FFEdge* witness_edge = nullptr; // explain a replay, never constrain the search
    std::function<const FFNode*(const slang::ast::ValueSymbol&, uint32_t)> clock_driver;
};

struct ArrivalInput {
    Bit bit;
    std::string name;
    std::optional<bool> level;
    bool source, trigger;
};

/// Look for a transient by letting the direct uses of one FF output switch in order.
std::shared_ptr<HoldCheck::ArrivalProbe> probeArrivals(const BitGraph& graph, Bit root,
                                                       const std::vector<uint32_t>& cone,
                                                       const std::vector<ArrivalInput>& inputs);

struct HoldResult {
    HoldCheck check;
    std::string edge_order;
    bool every_edge = false;   // the payload changes at each edge of its clock, whatever the inputs do
    bool no_condition = false; // the payload is captured at each edge of the other clock, or at none
    std::string caveat;        // Proven: why the capture can still be unsafe
    bool direct_copy = false;
    bool word_probe = false; // a single-bit reader triggered a word-level invariant check
    bool masked = false;     // incompatible conditions block every path at this edge
};

// Scratch space for one bit model. A different payload, clock or reset
// assumption needs its own proof. Cache only the structure at the receiver.
struct HoldInputs {
    struct Group {
        Word leaves;
        std::vector<uint64_t> readers; // one mask per leaf, up to 64 capture bits
    };
    Word capture;
    std::vector<Group> groups;
    size_t steps = 0;

    struct GuardCone {
        Word roots, outputs, candidates;
        // Dense local operands, except that leaves keep their original Bit in a.
        std::vector<BitGraph::Node> nodes;
    };
    GuardCone guards;
};

/// Throws BitGraph::TooLarge when the design outgrows the model.
HoldResult searchHold(BitModel& model, const HoldQuery& query, HoldInputs& inputs);

/// Identify direct and feedback-mux data arms. This is a partial diagnostic.
std::vector<HoldCheck::CopyLane> captureCopies(BitModel& model, const HoldQuery& query);

/// Check arbitrary-state source retention independently of the receiver.
std::optional<HoldCheck> sourceInvariant(BitModel& model, const HoldQuery& query, HoldInputs& inputs,
                                         HoldCheck* failure = nullptr);

/// Prove that a scalar port request stays low from reset release.
std::optional<HoldCheck> inactiveRequest(BitModel& model, const HoldQuery& query, Bit request);

/// Check receiver retention and mode-specific data path isolation.
std::optional<HoldCheck> receiverInvariant(BitModel& model, const HoldQuery& query, HoldInputs& inputs);

} // namespace sv_cdccheck
