#pragma once

#include "sv-cdccheck/declaration.h"
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <optional>
#include <set>
#include <memory>
#include <map>
#include <cstdint>
#include <slang/text/SourceLocation.h>

namespace slang {
class SourceManager;
}
namespace slang::ast {
class Expression;
class InstanceSymbol;
class ProceduralBlockSymbol;
class ValueSymbol;
} // namespace slang::ast

namespace sv_cdccheck {

struct LogicPaths;

// ─── Clock edge ───
enum class Edge { Posedge, Negedge };

inline const char* edgeName(Edge edge) {
    return edge == Edge::Posedge ? "posedge" : "negedge";
}

// ─── Clock Source: the physical origin of a clock ───
struct ClockSource {
    std::string id;              // unique id, e.g., "pll0_sys"
    std::string name;            // SDC name or auto-detected name, e.g., "sys_clk"
    enum class Type {
        Primary,       // SDC create_clock or auto-detected top port
        Generated,     // SDC create_generated_clock (divided, gated)
        Virtual,       // SDC create_clock with no physical port
        AutoDetected   // inferred from port name pattern
    } type = Type::AutoDetected;

    std::optional<double> period_ns;
    std::string origin_signal;   // SDC [get_ports ...] or auto-detected port path

    // For Generated clocks: link to master source
    ClockSource* master = nullptr;
    int divide_by = 1;
    int multiply_by = 1;
    bool invert = false;

    // True when the clock signal is driven by a combinational expression
    // inside the design (e.g. `assign clk_mux = sel ? clk_a : clk_b;`)
    // and that expression is NOT the output of a known glitch-free clock
    // mux primitive. Populated by ClockTreeAnalyzer::detectUnsafeCombClocks
    // and consumed by the Ac_cdc05 emitter in CdcRunnerUtils.
    bool is_unsafe_comb_clock = false;
    enum class Declaration { Inferred, Sdc, Yaml, Sgdc };
    Declaration declaration = Declaration::Inferred;
    // Keep the YAML group name when SDC names the same physical target.
    std::string yaml_signal;
    std::string sgdc_domain;                             // explicit logical group, separate from the physical source
    std::optional<std::pair<double, double>> sgdc_edges; // rising, falling (ns)
    bool duty_cycle_specified = false;
};

// ─── Clock Net: a hierarchical net carrying a clock ───
// Same physical clock may have different names at each hierarchy level.
// All ClockNets from the same source share the same ClockSource*.
struct ClockNet {
    std::string hier_path;       // e.g., "top.u_subsys.sys_clk"
    ClockSource* source;         // ultimate source (pointer equality = same domain)
    Edge edge = Edge::Posedge;
    bool is_gated = false;
    std::string gate_enable;     // if gated, the enable signal path
    // A proven chain of scalar inversions has a fixed polarity even
    // when different FFs sample opposite edges of this net.
    const ClockNet* phase_origin = nullptr;
    bool phase_inverted = false;
};

// ─── Domain Relationship: explicit relationship between two sources ───
struct DomainRelationship {
    ClockSource* a;
    ClockSource* b;
    enum class Type {
        Asynchronous,        // set_clock_groups -asynchronous
        SameSource,          // same PLL, same division
        Divided,             // integer-divided (harmonic)
        PhysicallyExclusive, // set_clock_groups -physically_exclusive timing assumption
        LogicallyExclusive   // set_clock_groups -logically_exclusive timing assumption
    } relationship;
    bool sdc_declared = false; // true for SDC set_clock_groups
    bool inferred = false;     // false for explicit SDC and YAML relationships
};

// ─── Clock Domain: a logical grouping of nets from the same physical clock ───
struct ClockDomain {
    std::string canonical_name;  // representative name (SDC name or top port name)
    ClockSource* source;
    Edge edge = Edge::Posedge;
    std::vector<ClockNet*> nets; // all hierarchical nets in this domain

    bool isSameDomain(const ClockDomain& other) const {
        return source == other.source && edge == other.edge;
    }
};

// ─── Reset Signal tracking ───
struct ResetSignal {
    std::string hier_path;
    std::string source_domain;           // unique FF driver's clock domain, when traced
    std::string driver_ff_path;          // unique FF driver through direct aliases, if known
    std::optional<bool> driver_inverted; // odd one-bit inversions from driver to this reset pin
    std::string declared_path;           // AST symbol path; may differ from generated analysis scope
    bool is_async = false;       // appears in sensitivity list (not just if-condition)
    enum class Polarity { ActiveLow, ActiveHigh } polarity = Polarity::ActiveLow;
};

struct ResetMuxInputs {
    std::string input0;
    std::string input1;
    std::string select;
    std::optional<bool> selected_input; // elaboration-time 0/1; absent for runtime or unknown selection
    std::string input0_source;          // direct connected net, when structurally resolved
    std::string input1_source;
    std::string select_source;
    std::vector<std::string> input0_dependencies; // possible inputs of a computed expression
    std::vector<std::string> input1_dependencies;
    std::vector<std::string> select_dependencies;
};

// ─── A 1-bit signal at one level ───
struct SignalLevel {
    std::string path; // declaring-scope path, as FFNode::clock_path
    bool high = true; // the level: 1 when true, 0 when false
    bool operator==(const SignalLevel&) const = default;
};

// ─── Flip-flop node in connectivity graph ───
// A term that is true whenever a flop loads (FFNode::load_gates): the
// signal `signal` is non-zero, or, with `partner`, `signal != partner` (or
// `signal ^ partner`). Both by declared path.
struct LoadGate {
    std::string signal;
    std::string partner;
};

// Packed offsets from the LSB, with exclusive upper bounds. Positional
// slices pair corresponding bits. Other routes, and all control ones,
// describe a dependency of the destination range on the source range.
struct BitRoute {
    int src_lo, src_hi, dst_lo, dst_hi;
    bool control;
    bool positional;
    bool broadcast = false; // one source bit drives every position in the destination interval
    // A deep RAM can repeat a column range in every word. Preserve a
    // conservative destination envelope for range-only consumers.
    bool word_aligned = false;
    int word_stride = 0;
    int source_stride = 0;
    int sourceWords() const { return source_stride ? (src_hi - src_lo - 1) / source_stride + 1 : 1; }
    int sourceColumns() const { return src_hi - src_lo - (sourceWords() - 1) * source_stride; }
    int words() const { return word_stride ? (dst_hi - dst_lo - 1) / word_stride + 1 : 1; }
    int columns() const { return dst_hi - dst_lo - (words() - 1) * word_stride; }
    bool connects(int src, int dst) const {
        if (src < src_lo || src >= src_hi || dst < dst_lo || dst >= dst_hi)
            return false;
        const int input = source_stride ? (src - src_lo) % source_stride : src - src_lo;
        const int output = word_stride ? (dst - dst_lo) % word_stride : dst - dst_lo;
        return input < sourceColumns() && output < columns() && (!(positional || word_aligned) || input == output);
    }
    auto operator<=>(const BitRoute&) const = default;
};

// The bits [first, last) of a variable that an expression reads.
struct BitsRead {
    const slang::ast::ValueSymbol* variable;
    int64_t first, last;
    auto operator<=>(const BitsRead&) const = default;
};

// A blocking write supplies the value read later in the same clock event.
struct BlockingRead {
    std::string signal;
    slang::SourceLocation write, read;
};

struct FFNode {
    std::string hier_path;       // e.g., "top.u_a.q_data"
    ClockDomain* domain;
    ResetSignal* reset = nullptr;
    std::vector<std::string> fanin_signals;
    std::string primitive_name;
    // Definition names of the modules enclosing this flop's module,
    // innermost first (for a flop in prim_flop inside prim_lc_sender:
    // {"prim_lc_sender", ...}). Empty for a flop in the top module and
    // for nodes built outside ff_classifier. Lets a recognizer require
    // a primitive's internal structure (prim_flop inside prim_lc_sender,
    // prim_flop inside prim_flop_2sync inside prim_lc_sync) instead of
    // trusting an instance or module name alone.
    std::vector<std::string> ancestor_primitives;
    // Bit width of the underlying variable. Populated by ff_classifier
    // when the slang VariableSymbol is available; left at 1 as a safe
    // default. Used by sync_verifier to flag wide-bus crossings without
    // gray code or handshake (Ac_cdc04).
    int width = 1;
    // True when ff_classifier walked the always_ff body and the
    // collected `fanin_signals` reflect the FULL set of runtime
    // input names. False when the FF was created via a fallback
    // path (library-cell stub, opaque always_ff body) where the
    // empty fanin_signals does NOT mean "no inputs".
    // sync_verifier::findNextFF uses this to decide whether an
    // empty fanin is "definitively single source" (populated) or
    // "data is missing" (not populated). Optional fields stay after
    // the legacy positional fields used by test fixtures.
    bool fanin_populated = false;
    slang::SourceLocation location;
    // Owning module instance, excluding generate scopes. Needed to keep
    // leaf-name clock checks from resolving into an unrelated parent module.
    std::string module_path;
    // A scalar mux can select one FF or a known constant. The selector
    // must be checked against the clock graph before accepting the copy.
    struct SelectedCopy {
        const slang::ast::ValueSymbol* data = nullptr;
        const slang::ast::ValueSymbol* selector = nullptr;
    } selected_copy;
    // Signals used in conditions guarding assignments to this FF. These are
    // review clues, not proof that the capture enable is synchronized.
    std::vector<std::string> capture_conditions;
    // The loads of this FF: its writes that read a signal other than the FF
    // itself (a constant write or a plain hold is not a load).
    // load_condition_reads: declared paths of every signal read by the
    // if/case conditions around a load, by the select of a `c ? a : q`
    // hold on its right-hand side, by the `iff` of the clock, by the limits
    // of a loop around it or by the conditions of a jump (`break`, ...) that
    // can skip it, with a constant index as in `top.s[1]`. A counter or
    // temporary of the block is replaced by what it is computed from.
    // async_guard is left out. A field has the path of its struct: see
    // load_condition_bits for the flop that it is.
    // load_gates: per load, the terms that are true whenever it happens: the
    // condition of each if whose true branch holds the load, the select of a
    // `c ? a : q` hold and the `iff` of the only clock, split at `&&` / `&`
    // (LoadGate). An else branch,
    // a case item, `||` or `!` gives none. Empty when the FF has no load.
    std::vector<std::string> load_condition_reads;
    std::vector<BitsRead> load_condition_bits;
    std::vector<std::vector<LoadGate>> load_gates;
    // Declaring-scope path of the sequential timing event clock, when the
    // AST exposes one. SVA generation uses this instead of a bare domain name.
    std::string clock_path;
    std::string declared_path; // AST variable path for emitted signal references
    // The variable that this flop is a part of, the always block that writes it, and what the
    // writes assign to. The paths above do not identify them: scopes can repeat a name, and
    // mem[addr][7:0] is called mem[7:0]. Null for a library cell.
    const slang::ast::ValueSymbol* variable = nullptr;
    const slang::ast::ProceduralBlockSymbol* block = nullptr;
    std::vector<const slang::ast::Expression*> targets;
    FFNode* same_path = nullptr; // the next flop with this hier_path, set by ConnectivityBuilder
    bool temporary = false;      // its block writes it before each use: no flop unless something else reads it
    // True when, on every pass through its always block (outside the branch
    // its asynchronous reset runs), every bit of the flop is written and the
    // last write to each bit either copies it unchanged (a whole value or one
    // fixed bit of one, or bits from the same positions of an equally wide
    // value, as in `q[1] <= d[1]`) or sets a constant, and every bit is
    // copied on some pass. The last write wins: `q <= d; q[0] <= 1'b0;`
    // ties bit 0 off. if/else, case items with a default, and for/foreach
    // loops with constant bounds are followed. A reset or clear to a
    // constant is allowed, and so is a flop left out of the branch of its
    // block's asynchronous reset: it holds only while that reset is
    // asserted. An enable (a pass that holds a bit, including a flop left
    // out of a synchronous reset branch), logic on the data (~q, q + 1, a
    // ternary), moved bits, a dynamic index or a bit tied to a constant
    // leave it false. Library flip-flop cells are plain. Only such a flop
    // can extend a synchronizer chain past its first two stages.
    bool plain_capture = false;
    // For a plain_capture flop: when a clock edge copies every bit at once,
    // as alternatives (any one suffices) of 1-bit signal levels sampled at
    // that edge, all of which must hold: {{srst low}} for a flop that a
    // synchronous reset or clear `srst` sets to a constant. One empty
    // alternative (the default): every edge outside the asynchronous reset.
    // No alternative: svlens cannot state when (a case item, a multi-bit or
    // compound condition, a signal the block writes with a blocking
    // assignment, or another event of its sensitivity list, such as an
    // asynchronous reset svlens does not recognize by name, selects the
    // copy), so no stage-transfer assertion covers this flop.
    std::vector<std::vector<SignalLevel>> copy_conditions{{}};
    // Stages of a self-shift register synchronizer (`q <= {q[N-2:0], d}`,
    // per-element `q[i] <= q[i-1]`, or the reverse direction): N when it
    // shifts on every clock and its module reads only the element shifted
    // out last, as in pulp's sync.sv. 0 for any other flop, including a
    // deserializer read in parallel, an enabled shift, or feedback through
    // logic (q <= q ^ d). Each stage is width / N bits wide.
    int shift_stages = 0;
    // A Johnson (twisted-ring) counter: outside its block's asynchronous reset
    // branch, every write to the flop shifts the whole flop one place and
    // feeds the bit shifted out back in inverted (`q <= {q[N-2:0], ~q[N-1]}`
    // or `{~q[0], q[N-1:1]}`, possibly under an enable), and that reset loads
    // a Johnson state (0..01..1 or 1..10..0). Each clock then changes at most
    // one bit. A binary counter, a ring without such a reset, a synchronous
    // load or clear, a ring built from separate flops or bit writes, and any
    // other write leave it false.
    bool twisted_ring = false;
    // A unit-step counter: outside its block's asynchronous reset branch
    // (which loads a constant), every write loads `q + step`, step 1 or a
    // 0/1 value (a 1-bit signal, zero-extended or `{'0, en}`), directly or
    // through a net or variable one continuous assignment drives with it.
    bool unit_counter = false;
    // A structural self-shift can have taps or an enable. Only a full
    // chain qualifies for the extended stage count in shift_stages.
    bool self_shift = false;
    // How many bits up (or down, if negative) each value of a self_shift moves
    // from one stage to the next. 0 if that is not the same for all stages.
    int shift_step = 0;
    // The bits of a self_shift from its first stage to its last, if each stage is one bit.
    std::vector<int> shift_order;
    // FFClassifier::proveShifts() found the shift, so an index in its writes
    // is a loop variable and not an address. If it takes the crossing itself,
    // nothing else reads its first stage. Behind a capture flop its first bit
    // is a later stage, which others may read.
    bool proven_shift = false;
    // An enabled shift of which nothing, its enable included, reads an element
    // but the one shifted out last. The enable is not of another clock. It counts
    // two stages, as does one that hands its last element on in the same clock
    // (`s = {s[0], d}; q <= s[1];`).
    bool enabled_shift = false;
    // The bits [first, second) read where no edge shows it: by the flop's own
    // conditions, such as an enable, or by an event, such as a clock pin.
    std::vector<std::pair<int, int>> other_reads;
    // The data that the flop takes from itself, which no edge shows either. Positional only if unchanged.
    std::vector<BitRoute> own_routes;
    // From what its own enable, clear or select reads to the bits that it controls.
    std::vector<BitRoute> own_controls;
    // The bits [first, second) that take data from no known flop, which no edge shows: from an input port, or from a
    // signal without a known driver, such as the output of a module without a body.
    std::vector<std::pair<int, int>> outside_data;
    size_t own_inputs = 0; // how many of fanin_signals name the flop itself
    // The signals behind the variables of fanin_signals that the block writes first, and the paths of those that a
    // routine of another scope reads.
    std::vector<std::string> stored_inputs;
    std::shared_ptr<const BlockingRead> blocking_read;
    bool overlaps = false; // another flop of its block is a part of it, or it is a part of that one
    // The bits [first, second) of its variable that this flop is, if it is not all of it. Bit 0 is the first of them.
    std::vector<std::pair<int64_t, int64_t>> parts;
    // The declared path of the counter whose gray code this flop holds:
    // outside its asynchronous reset branch (which loads a constant), every
    // write loads a proven one-bit code of b, where b is that counter or a
    // net or variable driven with `counter + step`. The code is the
    // standard `b ^ (b >> 1)`, directly or through a net or variable one
    // continuous assignment drives with it, or a conversion through a
    // function call (`dec2gray(b)`) or a concatenation (`{b[MSB], ^b}`)
    // proven by evaluating it on every input of the flop's width (at most
    // 12 bits). Empty otherwise. The flop is gray-coded only when that
    // counter is a unit_counter flop of its own domain (SyncVerifier
    // checks). An always_comb driver is not followed: SyncVerifier proves such
    // RTL on a model of its logic (countBehind()).
    std::string gray_counter;
    // For a conversion proven by evaluation: the code of 0. The flop
    // matches its counter only when the counter resets to 0 and this flop
    // resets to that code (the standard form instead resets to the gray
    // code of whatever the counter resets to).
    std::optional<uint64_t> gray_code_at_zero;
    // For a unit_counter: the next-value net or variable it loads
    // (`q <= q_next`), by declared path; empty when it loads `q + step`
    // itself. For a gray_counter flop: b when b is such a next-value net
    // rather than the counter. A gray register of a next-value net matches
    // its counter only when the counter loads that same net, so both take
    // the same step.
    std::string counter_next;
    std::string gray_next;
    // For a unit_counter or a gray_counter flop: the if/case branches every
    // write outside its asynchronous reset sits in, as a key that is equal
    // only for the same branch conditions ("" when the writes are
    // unconditional), so separate always blocks under the same enable key
    // alike; nullopt when the writes sit in different branches.
    // A gray register matches its counter only with the same key, so it
    // updates in step with the counter instead of sampling it now and then.
    std::optional<std::string> update_guard;
    // For a unit_counter or a gray_counter flop: the one constant its
    // asynchronous reset loads (at most 64 bits). A gray register matches its
    // counter only when it resets to the gray code of the counter's reset.
    std::optional<uint64_t> reset_value;
    struct ResetStage {
        bool asserted_value;
        std::string input; // empty for the constant-load first stage
        std::string lane;  // the path of a flop that is an element of a variable and has no declared_path
    };
    std::optional<ResetStage> reset_stage;
    // Uses missing from the data fanout, including a gated clock or reset.
    bool drives_event_or_primitive = false;
    // Unpacked memory reads use flattened offsets. Keep the storage span
    // separate from the width of a single sampled value.
    int storage_bits = 0;
    // Element count when this flop is an unpacked array (a memory),
    // 0 for a plain register. A depth-1 memory has storage_bits equal
    // to its element width, so the depth is what tells it apart from
    // a register of the same width.
    int storage_depth = 0;
    // Written at an index that comes from a register or a port.
    bool addressed = false;
    // The sampled value depends on a top input without an intervening FF.
    bool samples_input = false;
    // Unmodified top input or a single input bit, before adding the assignment guards.
    std::string input_port;
    std::vector<std::string> input_logic_sources; // primary inputs combined before this sample
    const FFNode* copied_from = nullptr;          // sole unmodified register input, including wire aliases
    bool nonblocking_copy = false;                // single unconditional load on an unqualified edge
    // Single memory write indexed by a named signal or one of its slices.
    std::string storage_index;
    // Nonempty only for an exact conjunction guarding a single running write.
    std::vector<SignalLevel> write_enable;
    // A structural reset candidate only for this flop's control edge.
    // Keep data dependencies and Gray/SVA reset assumptions separate.
    SignalLevel async_guard;
    // The signals with a reset name that clear this flop at the clock edge and otherwise only keep it from its loads:
    // the load conditions can read them although they are no settled flops, unless an unsettled flop has a part in
    // them.
    std::vector<std::string> sync_resets;
    // Sorted, disjoint half-open intervals where the second stage
    // does more than copy. A mixed result cannot prove a full chain.
    struct MaskedCopy {
        std::string input;
        struct Range {
            int lo, hi;
            bool inverted;
        };
        std::vector<Range> affected;
    } masked_copy;
    // SGDC input chains only. Static slices need not preserve order or coverage.
    std::string slice_input;
    bool partial_slices = false;
    // A scalar expression is sampled on every active edge. It is not a copy.
    bool unconditional_logic_load = false;
    bool scalar_load = false; // one unguarded, untimed nonblocking write to a scalar
    int bitSpan() const { return storage_bits ? storage_bits : width; }
};

/// Synchronizer type
enum class SyncType {
    None,
    TwoFF,   // plain flop chain of exactly 2 counted stages
    ThreeFF, // plain flop chain of exactly 3 counted stages
    GrayCode,
    Handshake,
    AsyncFIFO,
    MuxSync,
    PulseSync,
    JohnsonCounter,
    SyncCell,  // capture inside a registered (--sync-cell) synchronizer instance
    Multirail, // prim_lc_sender multirail encoding into prim_lc_sync's flop chain
    DiffPair,  // prim_alert_sender/receiver differential pair into prim_diff_decode
    NFF        // plain flop chain of 4 or more stages; CrossingReport::sync_stages holds N
};

/// A plain flop-chain synchronizer (two_ff, three_ff or n_ff), as opposed to
/// the gray-code, handshake, ... classifications built on such a chain.
[[nodiscard]] inline bool isFlopChainSync(SyncType type) {
    return type == SyncType::TwoFF || type == SyncType::ThreeFF || type == SyncType::NFF;
}

/// The flop-chain SyncType for a chain of @p stages counted stages.
[[nodiscard]] inline SyncType flopChainSyncType(int stages) {
    return stages <= 2 ? SyncType::TwoFF : stages == 3 ? SyncType::ThreeFF : SyncType::NFF;
}

/// Check if a value is a power of 2 (and non-zero)
[[nodiscard]] inline bool isPowerOf2(uint64_t val) {
    return val != 0 && (val & (val - 1)) == 0;
}

// A final combinational fan-in of a top-level output, without a
// fictitious sampling clock or capture register.
struct OutputRoute {
    const FFNode* source;
    std::string port;
    BitRoute bits;
    std::string operation;
};

/// Edge between two FFs in the connectivity graph
struct FFEdge {
    const FFNode* source = nullptr;
    const FFNode* dest = nullptr;
    std::vector<std::string> comb_path;
    SyncType sync_type = SyncType::None;
    bool has_comb_logic = false; // combinational logic between source and dest FF
    bool control_only = false;   // address or condition, never a stage transfer
    std::vector<BitRoute> bit_routes;
    bool mux_select = false;
    bool reconvergent = false;
    std::string operation;
    bool bit_mapping_missing = false; // bit tracing ran but could not identify a captured lane
    bool bit_mapping_partial = false; // another input to the same capture escaped the bit walk
    // A runtime address selects the receiving storage.
    bool indexed_write = false;
    // A runtime index picks the value read, from this source or another one.
    bool indexed_read = false;
    // Independent of has_comb_logic. Never use an inverter as an identity
    // for reset, protocol qualification or stage-equality assertions.
    enum class ScalarPath { Unknown, Wire, Inverter };
    ScalarPath scalar_path = ScalarPath::Unknown;
    bool display_partial = false; // this FF pair may lack routes, only for HTML
    uint32_t display_path = 0;    // representative live route, only for HTML
};

/// Crossing severity
enum class Severity {
    None,       // same domain
    Info,       // properly synchronized
    Low,        // gated clock crossing
    Medium,     // harmonic crossing
    High        // async crossing, no sync
};

/// Violation category
enum class ViolationCategory {
    Violation,    // no synchronizer on async crossing
    Caution,      // synchronizer with quality issue
    Convention,   // naming issue
    Info,         // properly synchronized
    Waived        // user-waived
};

/// A single CDC crossing report entry
struct ReqAckDataContract {
    std::string instance_path;
    bool src_to_dst = true;
    uint32_t width = 0;
};

struct FifoTransferContract {
    std::string instance_path;
    bool write_pointer = true;
};

/// A crossing that belongs to a recognized async-FIFO structure: one
/// storage memory plus gray-coded write/read pointers synchronized in
/// both directions inside one instance scope (SyncVerifier phase 5b).
/// `role` is "storage" for the data path out of the memory,
/// "write_pointer" / "read_pointer" for the pointer synchronizers.
/// The verifier requires structural proof for both Gray pointers.
/// A legacy annotation with gray_proven=false cannot lower severity.
struct FifoStructure {
    std::string instance_path;
    std::string role;
    bool gray_proven = false;
};

/// Waiver that suppressed a crossing (or, in AnalysisResult::unused_waivers,
/// a file waiver that matched nothing in this run).
struct WaiverRecord {
    std::string id;       // waiver id from the YAML file; empty for inline waivers
    std::string crossing; // "src -> dst" glob pair, when the waiver names a crossing
    std::string pattern;  // glob matched against either endpoint
    std::string reason;
    std::string owner;
    std::string date;
    bool inline_comment = false; // `// svlens: waive ...` source comment
    std::string original_id;     // crossing id before it was waived
    ViolationCategory original_category = ViolationCategory::Violation;
};

/// Designer declaration (--declare) that downgraded a crossing to INFO
/// (or, in AnalysisResult::unused_declarations, a declaration that matched
/// no eligible crossing in this run). The downgrade rests on the declared
/// intent, not on structural evidence.
struct DeclarationRecord {
    std::string id;       // declaration id from the YAML file
    std::string kind;     // quasi-static | async-input | protocol-assumed
    std::string signal;   // source-signal glob, when the declaration names one
    std::string crossing; // "src -> dst" glob pair, when it names a crossing
    std::string pattern;  // glob matched against either endpoint
    std::string reason;
    std::string owner;
    std::string date;
    std::string original_id; // crossing id before it was downgraded
    ViolationCategory original_category = ViolationCategory::Violation;
};

inline constexpr size_t DefaultHoldMaxSteps = size_t(1) << 24;

// Whether the source holds a payload captured under a synchronized enable.
struct HoldCheck {
    enum class Status { Unproven, Violated, Proven, Conditional } status = Status::Unproven;
    std::string reason;                            // what stopped the search, or how the payload changes
    std::vector<std::string> assumptions;          // conditions the verdict depends on
    std::vector<std::string> trace;                // shortest clock-edge sequence to a changed capture
    std::shared_ptr<struct HoldWaveform> waveform; // only for requested violation traces
    struct StepLimit {
        const char* phase;
        size_t budget, spent, requested, tracked_bits;
        std::optional<size_t> peak_rings = {};  // absent on auxiliary probes
        size_t max_steps = DefaultHoldMaxSteps; // before sharing the pass budget
    };
    std::shared_ptr<const StepLimit> step_limit;
    struct ResourceLimit {
        const char *kind, *phase;
        size_t limit, budget, spent, tracked_bits, peak_rings;
    };
    // An earlier step limit can coexist with a different stop on retry.
    std::shared_ptr<const ResourceLimit> resource_limit;
    // A reachable candidate in the free-clock model is not a replayed trace.
    struct ClockReplay {
        struct SamplingClock {
            std::string reg, pin, event, edge;
        };
        std::string kind;
        SamplingClock sampling;
        size_t candidate_rounds, tracked_bits;
        SamplingClock related;
        std::string driver_register, driver_clock, driver_event;
        size_t folded_gates = 0;
        std::string blocker;
        size_t failed_step = 0, parent_edges = 0;
        struct Cycle {
            size_t start, period, state_bits;
            std::string reset;
            int reset_active;
        };
        std::optional<Cycle> cycle;
        struct DriverInput {
            std::string role, signal;
            std::string reg, clock, event;
        };
        std::vector<DriverInput> driver_inputs;
        bool driver_inputs_incomplete = false;
    };
    std::shared_ptr<const ClockReplay> clock_replay;
    // Parent advances needed to realise the effective events in a logical trace.
    struct DividerReplay {
        std::string side, generated_clock, generated_event;
        std::string parent_clock, parent_event, reset;
        int reset_active = 0;
        size_t state_bits = 0, folded_gates = 0;
        struct Release {
            std::string reg;
            int active;
            size_t parent_edge = 0;
        };
        std::optional<Release> release;
        struct Tick {
            size_t step, parent_edges;
        };
        std::vector<Tick> ticks;
    };
    std::shared_ptr<const DividerReplay> divider_replay;
    struct FocusedRetry {
        size_t previous_budget, budget, rows;
    };
    std::shared_ptr<const FocusedRetry> focused_retry;
    struct CaptureWindow {
        std::string source_bit, receiver_bit, dest_clock;
        bool copy;
        size_t previous_clock_step, change_step; // one-based, zero when absent
        bool control_only = false;               // the selected bit pair has no data route
    };
    std::shared_ptr<const CaptureWindow> capture_window;
    bool direct_diagnostic = false;
    // A second search under continuous clocks never discharges the original finding.
    struct Periodic {
        std::string status = "unsupported", reason, original_edges, edges;
        double source_period_ns = 0, dest_period_ns = 0;
        size_t cycle_edges = 0;
        std::optional<bool> original_order_possible;
        std::vector<std::string> trace, assumptions;
        std::shared_ptr<HoldWaveform> waveform;
        std::shared_ptr<const StepLimit> step_limit;
        std::shared_ptr<const ResourceLimit> resource_limit;
        std::shared_ptr<const ClockReplay> clock_replay;
        std::shared_ptr<const CaptureWindow> capture_window;
    };
    std::shared_ptr<Periodic> periodic;
    // A possible change in a prerequisite transfer leaves the payload unproven.
    struct DependencyCheck {
        std::string source, source_select, dest, dest_select;
    };
    std::shared_ptr<const DependencyCheck> dependency_check;
    struct InitialStateReachability {
        std::vector<std::string> power_up, reset_inputs, reset_edges, release_state;
    };
    std::shared_ptr<const InitialStateReachability> initial_state_reachability;
    // A hypothetical split sample leaves the ordinary hold verdict open.
    struct FanoutCheck {
        std::string source, stage, delayed_sampler, other_sampler;
        size_t split_edge = 0;  // one-based position in the operating trace
        bool old_value = false; // first-stage value before the transition
        std::optional<bool> delayed_value, other_value;
        // Without an explicit encoding, both readers copy the stage directly.
        bool delayedValue() const { return delayed_value.value_or(old_value); }
        bool otherValue() const { return other_value.value_or(!old_value); }
        InitialStateReachability startup;
        std::vector<std::string> assumptions, trace;
    };
    std::shared_ptr<const FanoutCheck> fanout_check;
    struct CopyLane {
        std::string source_select, dest_select;
        bool guarded;
    };
    std::vector<CopyLane> copy_lanes;          // structural data arms, independent of temporal proof
    std::vector<std::string> unsettled_inputs; // capture or clock gate inputs still requiring review
    std::vector<std::string> invariant_bits;   // sender subset when other lanes may change
    bool async_control_cut = false;            // no independent D or clock route at fixed FF outputs
    bool mode_masked = false;                  // an independent SGDC selection blocks the sender's data
    bool receiver_invariant = false;           // every destination bit retains its reset value despite a live source
    bool reset_masked = false;                 // reset-stable guards block every data path
    bool reset_held = false;                   // asynchronous control keeps all source bits at constant values
    bool reset_invariant = false;              // holds the declared asynchronous reset value after release
    bool completion_invariant = false;         // receiver can depend on the sender only after completion
    bool settled_invariant = false;            // sender reaches its steady value before the observed mode
    bool source_invariant = false;             // retains any starting value throughout the declared mode
    bool capture_interval = false;             // temporal search closed the interval before capture
    bool settled_data_independent = false;     // stable logic only, reconverging paths may still glitch
    // A split arrival in the reduced Boolean cone does not establish
    // physical delay, a reachable launch state or a data-hold violation.
    struct ArrivalProbe {
        struct Input {
            std::string signal;
            bool value;
        };
        std::string trigger, source_bit, dest_bit, expression;
        std::vector<Input> fixed_inputs;
        std::vector<unsigned> order;
        std::string d, flipped_d;
        const char* role() const { return flipped_d.empty() ? "trigger" : "condition"; }
    };
    std::shared_ptr<const ArrivalProbe> arrival_probe;
    const char* path_exclusion = nullptr; // proven absence in this model, no transfer to time
};

struct PhaseControl {
    std::string signal;
    bool is_register;
    std::string clock_root; // only for a register with a traceable input clock
};
using PhaseControls = std::shared_ptr<const std::vector<PhaseControl>>;

struct DeliveryOutcome {
    struct Step {
        char edge;
        std::map<std::string, bool> inputs;
        bool accept, take, ready = false, offer = false, pending = false;
        std::string sent, expected, received;
    };
    struct Recovery {
        std::vector<Step> trace;                    // branch from the state immediately before loop_start
        std::map<std::string, bool> changed_inputs; // only for a change on the final edge alone
        std::string reason;
    };
    std::string status = "unproven", classification, reason;
    std::vector<Step> trace;
    std::optional<size_t> loop_start; // zero-based first event of the repeatable suffix
    std::optional<Recovery> recovery;
};

struct DeliveryCheck : DeliveryOutcome {
    enum class Property { Delivery, Progress, Return, Ready, Accept };
    struct FailureMode {
        std::string status = "unproven", reason;
        std::optional<bool> can_be_first;
        std::vector<Step> trace; // the primary mode uses the enclosing trace
    };
    Property property = Property::Delivery;
    std::map<std::string, FailureMode> failure_modes;
    using Liveness = DeliveryOutcome;
    std::optional<Liveness> liveness;
    std::string name, clock_model, source_clock, dest_clock, accept, take, reset;
    std::string progress_allow, return_ready, source_offer;
    uint32_t progress_source_edges = 0, progress_dest_edges = 0;
    bool reset_active = false;
    std::optional<double> source_period_ns, dest_period_ns;
    std::string failure;
    std::vector<std::string> assumptions;
};

struct TaskLimit {
    std::string task, kind;
    size_t limit;
    slang::SourceLocation call, stopped_at;
    std::string signal; // shared state or the destination of a value that could not be resolved
    struct Context {
        std::string cause;
        slang::SourceLocation location;
        std::string target_kind;
    };
    std::optional<Context> context;
};

struct CrossingReport {
    std::string id; // e.g., "VIOLATION-001"
    ViolationCategory category = ViolationCategory::Info;
    Severity severity = Severity::None;
    std::string source_signal;
    std::string dest_signal;
    ClockDomain* source_domain = nullptr;
    ClockDomain* dest_domain = nullptr;
    std::vector<std::string> path;
    SyncType sync_type = SyncType::None;
    // Flop stages counted on the recognized synchronizer chain (a self-shift
    // register counts its width). Empty when no chain was counted: sync
    // cells, mux-sync data paths, unsynchronized crossings.
    std::optional<int> sync_stages;
    bool parallel_capture = false; // distinct first-stage bits reach a second capture
    std::string recommendation;
    std::string rule;  // SpyGlass-compatible rule ID, e.g. "Ac_cdc01"
    std::string relationship;   // asynchronous, divided, same_source, logically_exclusive, etc.
    std::string rationale;      // human-readable explanation for the classification
    std::optional<double> timing_basis_ns; // relevant timing period used for reasoning, if available
    bool sdc_false_path = false;           // matching timing exception; never evidence of CDC safety
    std::optional<double> sdc_max_delay_constraint_ns; // declared bound, never measured path delay
    bool sdc_max_delay_datapath_only = false;
    bool sdc_max_delay_ambiguous = false;
    // Declared SDC multicycle path for this clock pair, recorded as timing
    // context only: relaxing STA capture edges is not synchronization and
    // never changes the CDC category.
    std::optional<int> sdc_multicycle_setup_cycles;
    std::optional<int> sdc_multicycle_hold_cycles;
    bool sdc_multicycle_start_referenced = false;
    bool sdc_multicycle_ambiguous = false;
    std::optional<WaiverRecord> waiver;                         // set only when category == Waived
    std::optional<DeclarationRecord> declaration;               // set only on a declaration-downgraded INFO
    std::vector<std::string> capture_conditions;                // destination FF control signals, if collected
    std::optional<ReqAckDataContract> reqack_data_contract;     // checked primitive port/parameter signature
    std::optional<FifoTransferContract> fifo_transfer_contract; // checked ready/valid port signature
    std::optional<FifoStructure> fifo_structure;                // recognized async-FIFO structure membership
    std::vector<std::string> fifo_review; // Local protocol concerns on an unresolved storage crossing
    // Preserve explicit -start / -end independently. Missing options stay unspecified.
    std::optional<bool> sdc_multicycle_setup_start;
    std::optional<bool> sdc_multicycle_hold_start;
    std::shared_ptr<const ClockPhase> clock_phase;
    struct DynamicPhase {
        std::string root;
        bool source_select, dest_select;
        std::optional<bool> opposite_edges; // nominal root edges with stable phase controls
        PhaseControls source_controls, dest_controls;
    };
    std::shared_ptr<const DynamicPhase> dynamic_phase;
    // A partial structural witness never changes this crossing's verdict.
    struct LaneEvidence {
        int source_lo, dest_lo, width; // ordinal offsets from the packed LSB
        std::string kind;
        std::string witness;
        std::optional<int> copies = std::nullopt;
    };
    std::vector<LaneEvidence> lane_evidence;
    // One example for a mixed second register. Offsets count from the packed LSB.
    struct StageRead {
        std::string reader;
        int first_offset, reader_offset;
        std::optional<int> other_first_offset, other_reader_offset;
    };
    std::shared_ptr<const StageRead> stage_read;
    // One traced control which prevents the data path counting as a synchronizer.
    struct CaptureSelector {
        std::string signal, clock, receiver_clock, reason;
        Edge edge, receiver_edge;
    };
    std::shared_ptr<const CaptureSelector> capture_selector;
    std::shared_ptr<const BlockingRead> blocking_read;
    std::shared_ptr<const TaskLimit> task_limit;
    uint8_t trace_issues = 0;    // Setup_trace only, grouped by cause
    bool direct_capture = false; // all readers copy the source on passing edges outside reset
    std::shared_ptr<const DeliveryCheck> delivery_check;
    std::optional<HoldCheck> hold_check; // on mux_sync rows, and on violations that were searched
};

struct SgdcResetSynchronizer {
    std::string path, reset, clock;
    bool high;
    size_t line;
};

// ─── Clock Database: owns all clock-related objects ───
struct ClockDatabase {
    std::vector<std::unique_ptr<ClockSource>> sources;
    std::vector<std::unique_ptr<ClockNet>> nets;
    std::vector<std::unique_ptr<ClockDomain>> domains;
    std::vector<DomainRelationship> relationships;
    std::vector<std::unique_ptr<ResetSignal>> resets;
    // External launch/capture contracts, separate from the observed FF domains.
    std::unordered_map<std::string, ClockDomain*> sgdc_port_clocks;
    // Explicit active levels and their unambiguous direct or inverted aliases.
    // A declaration alone is not evidence of reset use or safe release.
    std::vector<SgdcResetSynchronizer> sgdc_reset_synchronizers;
    std::unordered_map<std::string, bool> sgdc_resets;
    std::unordered_map<std::string, bool> sgdc_reset_sync;
    std::unordered_map<std::string, SignalLevel> sgdc_reset_pins;
    // Only overlapping declarations need a path back to each local assumption.
    std::unordered_map<std::string, std::string> sgdc_reset_parent;
    std::map<std::string, bool> sgdc_case_analysis;
    std::vector<std::string> sgdc_quasi_statics;
    const SignalLevel* declaredReset(const FFNode& ff) const {
        const auto it = sgdc_reset_pins.find(ff.async_guard.path);
        return it != sgdc_reset_pins.end() && it->second.high == ff.async_guard.high ? &it->second : nullptr;
    }

    // Lookup: hierarchical signal path → ClockNet
    std::unordered_map<std::string, ClockNet*> net_by_path;
    // Structural root provenance, including known gates/dividers. A
    // unique matching root proves only a divided/related relationship
    // (a timing-review CAUTION), never a safe capture; ambiguous roots
    // are absent and prove nothing.
    std::unordered_map<std::string, ClockSource*> root_by_path;
    // A physical event path reached through direct aliases and zero or
    // more low-latched AND gates. The origin stops at a clock divider.
    struct GateBranch {
        std::string origin;
        bool gated;
    };
    std::unordered_map<std::string, GateBranch> gate_branches;
    // Dividers and gate latches that a second block writes, too.
    std::set<std::string> written_twice;
    // Exact signal levels assumed only for this clock analysis mode.
    std::map<std::string, bool> clock_case_analysis;
    // Last transparent alias before the driver of each sampled clock.
    std::unordered_map<std::string, std::string> event_drivers;
    // Event paths reaching a live mux through transparent aliases.
    std::unordered_set<std::string> mux_events;
    // Reporting evidence only. A live selector must never join domains.
    struct PhasePath {
        std::string root;
        // Interned polarity within one clock analysis. Bit 0 flips the phase.
        uint32_t polarity = 0;
        PhaseControls controls;
        bool live() const { return polarity > 1; }
    };
    std::unordered_map<std::string, PhasePath> phase_paths;
    // A generated pin to its declared master, only for unit copies
    // independently traced through RTL aliases and low-latched gates.
    std::unordered_map<std::string, GateBranch> verified_gate_masters;
    // Directed direct-assignment and port aliases. The reset checker uses
    // these to find a unique FF driver without a global same-leaf guess.
    // This is not a complete reset tree.
    std::unordered_map<std::string, std::vector<std::string>> directed_aliases;
    // Static one-bit part selects supplement output names only. These
    // edges do not propagate clock domains or reset declarations.
    std::vector<std::pair<std::string, std::string>> output_slice_aliases;
    // Multiple drivers and opaque net connections prevent a release proof.
    std::unordered_set<std::string> ambiguous_reset_routes;
    // Reset-only one-bit inversion edges. These must not merge clock domains
    // or propagate clock roots as transparent aliases.
    std::unordered_map<std::string, std::vector<std::string>> reset_inversions;
    // A scalar reset input fed by one constant-selected bit of an integral
    // vector. Used only for reset-driver provenance, never clock lineage.
    std::unordered_map<std::string, std::vector<std::string>> reset_selected_aliases;
    // A reset-named integral struct field crosses a same-shaped module port.
    // Project only an observed constant index during reset reporting; never
    // merge these paths into the clock alias graph.
    std::unordered_map<std::string, std::vector<std::string>> reset_indexed_field_aliases;
    // Recognized two-input mux ports are conditional reset-route candidates,
    // not transparent aliases or evidence of a synchronized reset.
    std::unordered_map<std::string, ResetMuxInputs> reset_mux_inputs;
    // Lookup: canonical domain name → ClockDomain
    std::unordered_map<std::string, ClockDomain*> domain_by_name;

    ClockSource* addSource(std::unique_ptr<ClockSource> src);
    ClockNet* addNet(std::unique_ptr<ClockNet> net);
    ClockDomain* findOrCreateDomain(ClockSource* source, Edge edge);
    ClockDomain* domainForSignal(const std::string& hier_path) const;
    // A null entry is ambiguous even after preferring SDC/SGDC declarations.
    std::unordered_map<std::string, ClockSource*> constraintSources() const;
    bool sameCaptureDomain(const ClockDomain& a, const ClockDomain& b) const;
    bool sameGateOrigin(const FFNode& launch, const FFNode& capture) const;
    bool sameFifoReadClock(const FFNode& pointer, const FFNode& capture) const;
    std::string relationshipFor(const CrossingReport& crossing) const;
    bool isDividedCaution(const CrossingReport& crossing) const;
    bool isAsynchronous(const ClockDomain* a, const ClockDomain* b) const;
    std::optional<DomainRelationship::Type> relationshipBetween(const ClockDomain* a,
                                                                const ClockDomain* b) const;
    /// Check if the relationship between two domains was declared via SDC constraint
    bool isSdcDeclaredRelationship(const ClockDomain* a, const ClockDomain* b) const;
};

struct PortSummary {
    std::string port;
    bool input;
    std::vector<std::string> domains;
    std::vector<std::string> driver_aliases; // FF first, then direct aliases up to the output
};

struct StructuralSummary {
    std::vector<PortSummary> ports;
    // Effective reset roots and polarities, before applying waivers.
    std::map<std::pair<std::string, std::string>, size_t> rdc_edges;
};

/// Overall analysis result
struct AnalysisResult {
    ClockDatabase clock_db;
    std::vector<std::unique_ptr<FFNode>> ff_nodes;
    std::vector<FFEdge> edges;
    std::vector<CrossingReport> crossings;
    std::vector<WaiverRecord> unused_waivers; // file waivers that matched no crossing
    // File declarations that matched no eligible asynchronous
    // VIOLATION/CAUTION (a match on a waived crossing still counts as used).
    std::vector<DeclarationRecord> unused_declarations;
    const slang::SourceManager* sourceManager = nullptr;
    // Populated only by extended CDC runs, including designs with no ports.
    std::optional<StructuralSummary> structural;
    std::vector<ClockPhase> unused_clock_phases;
    const slang::ast::InstanceSymbol* top = nullptr;
    std::shared_ptr<LogicPaths> logic_paths;

    [[nodiscard]] int violation_count() const;
    [[nodiscard]] int caution_count() const;
    [[nodiscard]] int info_count() const;
    [[nodiscard]] int waived_count() const;
    [[nodiscard]] int convention_count() const;
};

} // namespace sv_cdccheck
