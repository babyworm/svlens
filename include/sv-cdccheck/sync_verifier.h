#pragma once

#include "sv-cdccheck/types.h"
#include <string_view>
#include <unordered_set>

namespace slang::ast {
class Compilation;
}

namespace sv_cdccheck {

struct SgdcSyncCell;

/// Pass 5: Synchronizer verification — pattern matching on crossing paths
///
/// For each crossing, examines the destination-domain FFs to detect
/// synchronizer patterns (2-FF, 3-FF, etc.).
/// Updates crossing reports with sync_type and adjusts category accordingly.
/// Also detects: reconvergence, combinational-before-sync, reset sync issues.
class SyncVerifier {
public:
    SyncVerifier(std::vector<CrossingReport>& crossings,
                 const std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                 const std::vector<FFEdge>& edges,
                 const ClockDatabase* clock_db = nullptr);

    /// With the compilation, the encoding of a pointer can also be proven on a model of its logic.
    void analyze(slang::ast::Compilation* compilation = nullptr);
    void reviewSgdc(std::vector<CrossingReport>& boundaries) const;

    /// After analyze(), search whether the source holds each payload that is
    /// captured under a condition, and grade those rows by the result.
    /// Optional direct-copy diagnostics are returned by row index so the
    /// caller can attach them after grading, declarations and waivers.
    std::vector<std::pair<size_t, HoldCheck>> reviewPayloadHold(slang::ast::Compilation& compilation,
                                                                bool collectWaveforms = false, size_t extraSteps = 0,
                                                                std::string_view directDestination = {},
                                                                std::string_view focusDestination = {});

    bool matchedAuxiliarySignal(const std::string& pattern) const { return auxiliary_patterns_.contains(pattern); }

    /// After analyze(), attach review hints without granting FIFO recognition.
    void reviewFifoProtocols(slang::ast::Compilation& compilation);

    /// Set minimum required synchronizer stages (default: 2).
    /// Every recognized flop-chain synchronizer (two_ff/three_ff/n_ff, and the
    /// gray-code, async-FIFO pointer, handshake, pulse and Johnson
    /// classifications built on such a chain) whose counted stages fall short
    /// is a VIOLATION (it counts toward the exit code). It keeps a rule a
    /// phase already gave it (Ac_cdc02, Ac_cdc03, Ac_cdc04, ...); the shortfall
    /// is stated in its recommendation. Sync cells and mux-sync data paths
    /// have no counted chain and are not checked.
    void setRequiredStages(int n) { required_stages_ = n; }

    void setHoldDepth(size_t rounds) { hold_depth_ = rounds; }
    void setHoldMaxSteps(size_t steps) { hold_max_steps_ = steps; }
    void setHoldBddNodes(size_t nodes) { hold_bdd_nodes_ = nodes; }
    void setHoldPeriodic(bool enabled) { hold_periodic_ = enabled; }

    /// Check actual synchronizer fan-in and bit paths instead of domain pairs.
    void setExtendedChecks(bool enabled) { extended_checks_ = enabled; }

    /// Same-domain paths can also meet at an unregistered output. The
    /// caller keeps these routes alive through analyze().
    void setOutputRoutes(const std::vector<OutputRoute>& routes) {
        outputs_.clear();
        for (const auto& route : routes)
            outputs_[route.source].push_back(&route);
    }

    /// Hierarchical paths of instances of registered synchronizer cells
    /// (--sync-cell, cdc-config sync_cells, built-in defaults). A crossing
    /// whose destination FF lies inside one of them, and that no structural
    /// pattern already explains, is treated as synchronized (SyncType::SyncCell).
    void setSyncCellInstances(std::vector<std::string> paths) {
        sync_cell_instances_.clear();
        for (auto& path : paths)
            addSyncCellInstance(std::move(path));
    }

    // SGDC rules are owned by the caller through analyze().
    void addSyncCellInstance(std::string path, const SgdcSyncCell* rule = nullptr) {
        sync_cell_instances_.push_back({std::move(path), rule});
    }

private:
    std::vector<CrossingReport>& crossings_;
    const std::vector<std::unique_ptr<FFNode>>& ff_nodes_;
    const std::vector<FFEdge>& edges_;
    const ClockDatabase* clock_db_ = nullptr;

    /// Flop stages of the chain that starts at `first`: its shift_stages when
    /// it is a shift-register synchronizer (`q <= {q[N-2:0], d}`, read only
    /// at its last element), else 1, plus the same-domain single-source flops
    /// that follow it. After the second stage the chain ends where a stage
    /// also drives another flop or the next flop is not a plain capture of
    /// the stage's width (an enable, logic, a resize); after a shift-register
    /// synchronizer that width is one element. Any other self-shift register
    /// (a deserializer or enabled shift) counts 2 and ends the chain.
    int countSyncStages(const FFNode* first, const FFEdge* incoming, const FFEdge* inverter) const;
    const FFEdge* invertingStage(const FFEdge* incoming) const;

    /// True when the crossing has a counted chain shorter than required_stages_.
    bool missesRequiredStages(const CrossingReport& crossing) const;

    std::string uncopiedLanes(const FFEdge& edge) const;
    std::string partialCopyEvidence(const FFEdge& edge, CrossingReport& row) const;
    void reviewSgdcPorts(std::vector<CrossingReport>& boundaries) const;
    bool sameCaptureDomain(const ClockDomain* a, const ClockDomain* b) const;
    bool isSyncCopy(const FFEdge& edge, const ClockDomain* launch) const;

    /// Whether `edge` feeds an FF of the same domain with no logic in between, as in a sync
    /// chain. Follow only bits that the incoming edge actually delivers to the first FF.
    bool isNextStage(const FFEdge& edge, const FFEdge* incoming = nullptr) const;
    std::optional<int> directCaptureBit(const FFEdge& incoming) const;
    struct Reach {
        std::vector<const FFEdge*> absent;
        bool shared = false; // two inputs, or with `all` two bits of one, can reach the same bit
    };
    std::optional<Reach> absentInputs(const std::vector<const FFEdge*>& inputs, bool all) const;
    bool selectorAbsent(const FFEdge& control) const;
    bool holdsBetweenLoads(const FFNode& ff) const;
    // A different lane of a packed receiver can contain a mux.
    std::optional<BitRoute> directStageBit(const FFEdge& edge, const FFEdge* incoming) const;

    /// The first next stage of `ff`. A status register that samples `ff` is one as well, so a
    /// check that needs a certain next stage has to look at every edge.
    const FFNode* findNextFF(const FFNode* ff, const FFEdge* incoming = nullptr) const;

    /// True when `ff` qualifies as a single-source sync stage:
    /// either it has exactly one fanin signal, or its body wasn't
    /// walked (library-cell stub) so the empty fanin is meaningless
    /// rather than meaningful. Used by both findNextFF and the
    /// pulse-sync chain forward extension.
    static bool isSingleSourceFF(const FFNode* ff);

    /// Whether several flops that share one name, as `ar` for ar[0].en and ar[1].en, drive one bit of `ff`.
    bool mixesOneName(const FFNode& ff) const;

    /// Whether several signals make up the data of a flop, unless each of its bits takes one of them.
    bool isMixture(const FFNode& ff) const;

    /// Whether a bit that `edge` drives also takes another value: of another flop,
    /// of another bit as in `q <= s[i]`, or of the register itself.
    bool sharesDestBits(const FFEdge& edge) const;
    bool sharesDestBits(const FFNode& dest, const FFNode& source, const BitRoute& route) const;
    /// The same for two bits of the one input.
    static bool mixesOwnBits(const FFEdge& input);
    /// Whether an address can select between the words of this flop: it is written at one, or its scope has the pointers
    /// of a FIFO. Broader than detectAsyncFifoStructures(), as this only keeps a CAUTION from becoming a VIOLATION.
    bool isMemory(const FFNode& ff);

    /// Find the FFEdge that connects source to dest (for comb logic check)
    const FFEdge* findEdge(const std::string& source_signal,
                           const std::string& dest_signal) const;

    /// Post-processing: flag reconvergence when multiple signals from the
    /// same source domain cross to the same dest domain independently
    void detectReconvergence();

    /// Report the first observed same-bit join of independent sync chains.
    std::vector<CrossingReport> detectBitReconvergence();
    void detectLegacyBusCrossings();

    /// Post-processing: flag combinational logic before first sync FF
    void detectCombBeforeSync();

    /// Post-processing: check async resets crossing domains without reset sync
    void detectResetSyncIssues();

    /// Post-processing: crossings of three or more bits of a gray-coded register
    /// (isGrayCounter) are INFO gray_code, or async_fifo for a pointer name
    void detectGrayCodePattern();

    /// Post-processing: recognize an async-FIFO structure -- one storage
    /// memory plus equal-width, proven Gray pointers synchronized in both
    /// directions inside one instance scope -- and annotate its pointer
    /// and storage crossings with CrossingReport::fifo_structure. The
    /// annotation alone changes no category. Runs while
    /// reset_predecessors_ is alive because gray proof (isGrayCounter)
    /// needs it.
    void detectAsyncFifoStructures();

    /// Downgrade only plain Ac_cdc01 violations on an annotated FIFO
    /// storage path with both Gray encodings proven. The empty/full
    /// protocol and reset sequencing remain unverified.
    void propagateAsyncFifoStorage();

    /// Post-processing: a plain unsynchronized VIOLATION traced into the
    /// destination FSM/ack flop (dst_fsm_cs/dst_ack_q) of a prim_sync_reqack
    /// instance whose own req and ack crossings are both recognized
    /// handshakes, from the request's launch domain, is the handshake
    /// protocol's held-data/control path, not an independent crossing:
    /// the destination side only sees the synchronized request and an
    /// ack the caller asserts while that request is active, with the
    /// launch-domain data held stable until the ack. It becomes INFO
    /// handshake. Everything else keeps its verdict -- a same-named
    /// module without the recognized handshake pair, a source from a
    /// third domain, a source inside the primitive, CAUTIONs and
    /// related-clock crossings -- and the caller's hold/ack contract
    /// stays unverified. Runs late so every other phase still sees the
    /// original verdict.
    void propagateReqAckControl();

    /// Post-processing: a wide-bus Ac_cdc04 CAUTION whose source is the
    /// prim_flop inside a prim_lc_sender and whose capture flop is the
    /// prim_flop inside prim_flop_2sync inside a prim_lc_sync, at equal
    /// width, is the life-cycle multirail transfer those primitives are
    /// built for: per-bit skew at the synchronizer output can only
    /// produce transient values that are neither the On nor the Off
    /// encoding, which the receiver decode treats as disabled. It
    /// becomes INFO multirail (sync_stages kept, so --sync-stages still
    /// gates the chain). Everything else keeps its verdict -- a
    /// same-named sender or receiver without the internal prim_flop /
    /// prim_flop_2sync structure, a width mismatch, and every
    /// unsynchronized capture of the sender output (direct, through a
    /// combinational decode, or through a prim_lc_sync with its flops
    /// parameterized out) -- and the encoding values, the quasi-static
    /// sender, and the fail-safe receiver decode stay unverified. Runs
    /// late so every other phase still sees the original verdict.
    void recognizeLcMultirailSync();

    /// Post-processing: a wide-bus Ac_cdc04 CAUTION on one leg of an
    /// alert differential pair -- the 2-bit prim_generic_flop inside a
    /// prim_alert_sender (alert pair) or prim_alert_receiver (ping/ack
    /// pair), captured one bit at a time by the prim_flop inside
    /// prim_flop_2sync inside prim_diff_decode inside the opposite
    /// primitive, with the sibling leg captured by the same decoder
    /// instance -- is the differential transfer those primitives are
    /// built for: both legs flip together and prim_diff_decode's skew
    /// FSM tolerates them resolving one cycle apart, raising sigint
    /// only on a persistent inconsistent pair. It becomes INFO
    /// diff_pair (sync_stages kept, so --sync-stages still gates the
    /// chain). Everything else keeps its verdict -- a same-named
    /// sender without the internal prim_generic_flop, a plain split
    /// capture with no prim_diff_decode, a single leg reaching the
    /// decoder, logic in front of a leg, and every unsynchronized
    /// capture -- and the encoding values, the leg skew staying below
    /// the shortest clock period, and the handshake protocol stay
    /// unverified. Runs late so every other phase still sees the
    /// original verdict.
    void recognizeAlertDiffPairSync();

    /// Post-processing: detect handshake (req/ack) synchronizer pattern
    void detectHandshakePattern();

    /// Post-processing: detect pulse synchronizer pattern
    void detectPulseSyncPattern();

    /// Post-processing: unsynchronized data captured under a synchronized
    /// enable from its own source domain is INFO mux_sync
    void detectSyncedEnableCapture();

    /// Record the hold verdict on a mux_sync row and grade the row by it: only
    /// a proof keeps it INFO, everything else is an Ac_cdc15 finding.
    void applyHoldCheck(CrossingReport& row, HoldCheck check);
    void reviewEnableOverlap(CrossingReport& row, const FFEdge& data, const FFEdge& qualifier) const;
    // Data path -> overlapping enable input for the later SGDC review.
    std::unordered_map<const FFEdge*, const FFEdge*> overlapping_enables_;

    /// Post-processing: detect fan-out before sync completion. Returns the
    /// crossings, by index, with a second flop that may read one bit twice.
    std::vector<std::pair<size_t, const FFNode*>> detectFanoutBeforeSync();

    /// Post-processing: detect non-power-of-2 FIFO depth and flag caution
    /// Looks for DEPTH/SIZE/ENTRIES parameters in module scope and checks
    /// if the value is a power of 2. Also uses heuristic wrap-around detection.
    /// Limitation: parameters in parent modules are not detected.
    void detectNonPow2FIFO();

    /// Post-processing: a synchronized crossing whose source flop is a Johnson
    /// (twisted-ring) counter (FFNode::twisted_ring) is INFO johnson_counter,
    /// whether its bits cross one by one or as a bus.
    void detectJohnsonCounter();

    /// Post-processing: detect clock signal used as data input [Ac_cdc09]
    void detectClockAsData();

    /// Post-processing: detect an FF output used as an undeclared clock [Ac_cdc10]
    void detectDataAsClock();

    /// Post-processing: detect same signal crossing to multiple domains [Ac_cdc11]
    void detectMultiDomainCrossing();

    /// Post-processing: detect quasi-static signals [Ac_cdc12]
    void detectQuasiStaticSignals();

    /// Final pass: a counted chain shorter than required_stages_ is a
    /// VIOLATION whatever a later phase re-labelled it as, and its
    /// recommendation states the shortfall. Its rule stays as a phase set it
    /// (Ac_cdc01 only when none did).
    void enforceRequiredStages();

    /// Registered sync-cell instance containing `signal`, or nullptr.
    struct SyncCellInstance {
        std::string path;
        const SgdcSyncCell* rule;
    };
    const SyncCellInstance* enclosingSyncCell(const CrossingReport& crossing) const;

    /// True when `ff` holds the gray code of a counter: by the form of the RTL,
    /// or by a proof on the logic when it is written in another way.
    bool isGrayCounter(const FFNode& ff) { return hasGrayForm(ff) || countBehind(ff); }

    /// A closed single-bit cycle suffices for bus coherence, not FIFO pointer arithmetic.
    size_t grayRingSize(const FFNode& ff);

    /// True when `ff` holds the gray code of a unit-step counter flop of its
    /// own domain (FFNode::gray_counter, FFNode::unit_counter) and updates in
    /// the same branches as that counter (FFNode::update_guard) and, for the
    /// gray code of a next-value net, from the net the counter loads
    /// (FFNode::gray_next, FFNode::counter_next), and shares the counter's
    /// reset signal and polarity with a matching encoded reset value.
    bool hasGrayForm(const FFNode& ff) const;

    /// Makes the next three functions work, or ends that without a compilation.
    void modelPointers(slang::ast::Compilation* compilation);

    /// The register that counts for a gray-coded flop, which can be the flop itself (countOf()). Null without a proof.
    const slang::ast::ValueSymbol* countBehind(const FFNode& ff);

    /// Whether the storage of a FIFO can be written while its write pointer waits for the read side. Empty when this is
    /// not known.
    std::optional<bool> writesWhenFull(const FFNode& write_pointer, const FFNode& storage, const FFNode& read_pointer);

    /// Whether the second stage of a synchronizer reads a bit of the first one, of those that matter, more than once.
    /// Empty when this is not known.
    std::optional<bool> readsTwice(const FFNode& first, const FFNode& second, const std::function<bool(int)>& matters);
    // The bits of `source` that `dest` copies or inverts, for a loop, whose routes do not tell them apart. A bit of
    // `dest` that loads another function of them has a route from the whole source that is not positional.
    std::vector<BitRoute> copiedBits(const FFNode& source, const FFNode& dest);

    int info_counter_ = 0;
    int caution_counter_ = 0;
    int violation_counter_ = 0;
    std::vector<std::string> detector_ids_; // crossing ids as analyze() received them, by index
    int required_stages_ = 2;
    size_t hold_depth_ = 4096;
    size_t hold_max_steps_ = DefaultHoldMaxSteps;
    size_t hold_bdd_nodes_ = 1 << 20;
    bool hold_periodic_ = false;
    bool extended_checks_ = false;
    std::unordered_map<const FFNode*, std::vector<const OutputRoute*>> outputs_;
    std::vector<SyncCellInstance> sync_cell_instances_;
    std::unordered_set<std::string> auxiliary_patterns_;

    /// Precomputed indexes built at the start of analyze()
    std::unordered_map<std::string, const FFNode*> ff_by_path_;
    std::unordered_set<std::string> ambiguous_ff_paths_;
    /// The flop a declared path (FFNode::declared_path) names, or nullptr
    /// when no flop or several flops have it.
    std::unordered_map<std::string, const FFNode*> ff_by_declared_path_;
    std::unordered_map<const FFNode*, std::vector<const FFEdge*>> edges_from_;
    /// Without edges that only control the destination.
    std::unordered_map<const FFNode*, std::vector<const FFEdge*>> data_to_;
    /// The first edge from a flop to each destination path (findEdge).
    std::unordered_map<const FFNode*, std::unordered_map<std::string, const FFEdge*>> edge_to_;
    /// The answers of isMixture(), as a wide word has a crossing for each bit.
    mutable std::unordered_map<const FFNode*, bool> mixtures_;
    /// Flops that mixesOneName() leaves out: each bit provably takes one bit of a single name, or the source is a
    /// memory (isMemory).
    std::unordered_set<const FFNode*> one_source_;
    /// First stages that keep their value by a write of their own (holdsBetweenLoads).
    std::unordered_set<const FFNode*> held_;
    std::unordered_map<std::string, std::vector<std::pair<std::string, bool>>> reset_predecessors_;

    struct PointerLogic;
    std::shared_ptr<PointerLogic> pointer_logic_; // the model of the design, while analyze() can ask about it
    std::unordered_map<const FFNode*, const slang::ast::ValueSymbol*> counts_; // by the flop that holds the code
};

} // namespace sv_cdccheck
