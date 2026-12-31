#pragma once

#include <slang/ast/SemanticFacts.h>
#include <slang/text/SourceLocation.h>

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace connect {

struct PortInfo {
    std::string instancePath;
    std::string portName;
    slang::ast::ArgumentDirection direction;
    uint32_t width = 0;
    bool isSigned = false;
    slang::SourceLocation location;
    slang::SourceLocation binding{}; // actual expression in the parent, separate from declaration

    std::string fullPath() const {
        return instancePath + "." + portName;
    }
};

enum class ConnectionKind {
    Direct,
    Approximate
};

struct BitRange {
    int64_t low = 0;
    int64_t high = 0;
    uint64_t width() const { return static_cast<uint64_t>(high - low + 1); }
};

// Both extraction and baseline comparison use inclusive ordinal ranges.
inline void mergeBitRanges(std::vector<BitRange>& ranges) {
    std::ranges::sort(ranges, {}, &BitRange::low);
    size_t count = 0;
    for (const auto& range : ranges) {
        if (count && range.low <= ranges[count - 1].high + 1)
            ranges[count - 1].high = std::max(ranges[count - 1].high, range.high);
        else
            ranges[count++] = range;
    }
    ranges.resize(count);
}

// A net, select or cast that drops high bits before they reach the load.
struct Narrowing {
    std::string net;    // the connected net as written, e.g. "top.n" or "top.bus[3:0]"
    uint32_t width = 0; // bits that flow
    bool cast = false;  // an explicit cast of the net, not the net itself, is this narrow
};

struct Connection {
    PortInfo source;
    PortInfo dest;
    ConnectionKind kind = ConnectionKind::Direct;
    std::optional<BitRange> sourceBits; // connected ordinal bits of source port
    std::optional<BitRange> destBits;   // connected ordinal bits of destination port
    std::optional<Narrowing> narrowing;
    uint32_t extendedFrom = 0; // width of a narrower expression at an input port
    bool signExtended = false;
};

// One assignment whose positional bit correspondence could not be fully
// extracted. The total is unbounded; only the first examples are retained.
struct BitFlowGap {
    std::string scopePath;
    std::string reason;
    slang::SourceLocation location;
    uint32_t lhsWidth = 0;
    uint32_t rhsWidth = 0;
};

// Round 38: style-only observations recorded by ConnectionExtractor
// during the walk, consumed by ConventionChecker. Each observation
// captures a non-port style smell so the checker can emit lowRISC-
// style INFO entries without re-walking the slang AST.
struct StyleObservation {
    enum class Kind {
        LegacyAlwaysBlock,      // `always @*` instead of always_ff/always_comb
        AnonymousEnum,          // `enum { A, B } sig;` without typedef
        UnnamedGenerateBlock,   // `if (...) begin ... end` without `: name`
        ParameterNameViolation, // parameter not in expected case
        TypedefSuffixViolation, // typedef without `_t` / `_e` suffix
        ResetPolarityBad,       // comma-syntax or active-high reset in always_ff
        MissingDSuffix,         // _q-registered signal has no matching _d combinational driver
        WildcardPortConnection, // instance uses `.*` instead of named .port(signal) connections
        BareIntegerLiteral,     // integer literal without explicit width (e.g. bare `2` vs `8'd2`)
        // Round 39 review: split rules previously overloaded onto LegacyAlwaysBlock
        MissingQSuffix,     // always_ff non-blocking LHS lacks `_q`/`_q<n>` suffix
        BannedStateType,    // RTL variable declared with bit/int/byte/... (lowRISC requires logic)
        MissingCaseDefault, // case statement without `default:` branch
        MissingUniqueCase,  // case statement without `unique`/`priority` qualifier
        // US-39E source-text checks
        LineTooLong,        // source line exceeds max_line_length chars
        HardTab,            // source line contains a hard tab character
        TrailingWhitespace, // source line has trailing whitespace before newline
        // US-39F file-module naming checks
        MultipleModulesPerFile, // .sv file declares more than one module
        FileNameMismatch,       // .sv basename does not match the single module name
    };
    Kind kind;
    std::string scopePath;   // hierarchical path of the enclosing module
    std::string name;        // the offending name (parameter/typedef/etc.)
    std::string detail;      // human-readable message body
    slang::SourceLocation location;
    // Round 39 review: explicit line/column so JSON consumers can
    // surface precise locations without regex-parsing `detail`. For
    // raw-text observations (no slang::SourceLocation), the scanner
    // populates these directly from its line counter.
    uint32_t lineNumber = 0;
    uint32_t columnNumber = 0;
};

// Round 38 US-38D / US-38E: raw declaration captures consumed by
// ConventionChecker for regex-based pattern matching (parameter case,
// typedef suffix). Kept as a thin record so the extractor stays
// rule-agnostic.
struct DeclarationCapture {
    std::string scopePath;
    std::string name;
    slang::SourceLocation location;
};

// Synthesizability / latch-inference risk recorded by ConnectionExtractor
// during the procedural-block walk and consumed by SynthesizabilityChecker.
// Each entry is one diagnosable construct (e.g. a register-file misused as
// a variable-address memory that DC will infer as a latch). The extractor
// stays rule-light: it captures the offending signal + location + a ready
// message; the checker just maps these into Issues.
struct SynthRisk {
    enum class Kind {
        RegfileLatchInference, // clocked variable-index partial array write + combinational read -> DC latch (ELAB-978)
        IncompleteCombAssignment // always_comb signal assigned on some-but-not-all branches and read -> latch
    };
    Kind kind;
    std::string scopePath; // enclosing module hierarchical path
    std::string signal;    // offending array / signal leaf name
    std::string detail;    // human-readable message body
    slang::SourceLocation location;
    uint32_t lineNumber = 0;
    uint32_t columnNumber = 0;
    bool isError = false; // true -> ERROR severity (process-fatal); false -> WARN
};

// --trace and --sgdc: which input/inout ports of one instance each of its output
// ports can depend on, as a bit set (one bit per input) so that a wide
// instance costs outputs x inputs bits, not that many path strings.
struct PortDependencies {
    struct Copy {
        std::string input;
        BitRange inputBits; // ordinal slice copied to the whole output
    };
    std::unordered_map<std::string, Copy> copies;
    // A complete positional dependency can include inversions, repetitions
    // and constant holes. It is never evidence of an SGDC identity copy.
    struct Route {
        size_t inputBit;
        BitRange input, output;
    };
    std::unordered_map<std::string, std::vector<Route>> routes;
    // A necessary input interval, even when the other inputs have no
    // positional mapping. Aligned means only like-numbered bits can interact.
    struct Window {
        BitRange bits;
        bool aligned;
    };
    using Windows = std::unordered_map<size_t, Window>;
    std::unordered_map<std::string, Windows> windows;
    std::unordered_map<std::string, size_t> inputBit;               // input/inout port name -> bit
    std::unordered_map<std::string, std::vector<uint64_t>> outputs; // output port name -> input bits
    // An output that is absent is unknown: it may depend on any input.
    static bool has(const std::vector<uint64_t>& set, size_t bit) { return set[bit / 64] >> (bit % 64) & 1; }
};

struct ConnectionGraph {
    std::vector<Connection> connections;
    size_t bitFlowGapCount = 0;
    std::map<std::string, size_t> bitFlowGapReasons;
    std::vector<BitFlowGap> bitFlowGaps;
    std::vector<PortInfo> allPorts;
    std::unordered_map<std::string, std::vector<BitRange>> undrivenBits; // ordinal port or register input bits
    // Receiving port -> local wire -> proven holes in the wire's own ordinal space.
    std::unordered_map<std::string, std::map<std::string, std::vector<BitRange>>> undrivenOrigins;
    std::unordered_set<std::string> directInputGaps; // all missing bits originate on the actual wires
    std::unordered_set<std::string> connectedPorts; // ports with non-empty expressions
    struct OpenPort {
        enum class Kind { ExplicitOpen, EmptyPositional, Omitted };
        Kind kind;
        slang::SourceLocation location;
    };
    // Only unbound outputs with source evidence. An omitted pin points to the instance name.
    std::unordered_map<std::string, OpenPort> openPorts;
    std::unordered_set<std::string> tieOffPorts;    // ports connected only to compile-time constants
    std::unordered_set<std::string> constantZeroTieOffPorts; // ports tied to an explicit constant zero
    std::string topModule;
    std::vector<StyleObservation> styleObservations;
    std::vector<DeclarationCapture> parameters;
    std::vector<DeclarationCapture> typedefs;
    std::vector<DeclarationCapture> modules;
    std::vector<DeclarationCapture> instances;
    std::vector<DeclarationCapture> signals;
    std::vector<SynthRisk> synthRisks;
    struct DriverConflict {
        PortInfo net;
        std::vector<BitRange> overlap;
        struct Site {
            BitRange bits;
            slang::SourceLocation location;
            std::string port;
        };
        std::vector<Site> sites;
    };
    std::map<std::string, DriverConflict> driverConflicts;
    // --sgdc only: whole-port bindings to a single signal in the parent.
    std::unordered_map<std::string, std::string> pathBindings;
    // Directed whole-signal assignments. Empty means multiple or opaque writers.
    std::unordered_map<std::string, std::string> pathAssignments;
    // A selector bit controls a set of destination ranges, without
    // positional correspondence. An absent bit means the full input.
    using SelectorTargets = std::map<std::optional<int64_t>, std::vector<BitRange>>;
    std::map<std::pair<std::string, std::string>, SelectorTargets> selectorBits;
    // Keyed by instance path (see PortDependencies).
    std::unordered_map<std::string, PortDependencies> portDependencies;
    std::map<std::string, PortInfo> undrivenNets;     // local wire reads, indexed in undrivenBits
    std::map<std::string, PortInfo> undrivenCaptures; // D inputs, never combinational edges
    // A child port can bind directly to a parent port or local wire with no peer edge.
    struct ActualWidth {
        uint32_t width;
        bool isSigned;
        std::string net;
        bool dropsOnlyPadding = false;
    };
    std::unordered_map<std::string, ActualWidth> implicitWidthChanges;
    // Width and extension mode before an explicit resize to the port width.
    std::unordered_map<std::string, ActualWidth> explicitExtensions;

    // Widening uses the expression at the conversion, even if both
    // endpoints declare a different signedness from the intervening net.
    std::optional<bool> signExtends(const Connection& conn) const {
        if (conn.extendedFrom)
            return conn.signExtended;
        if (conn.sourceBits || conn.destBits || conn.source.width >= conn.dest.width)
            return {};
        const auto input = conn.dest.fullPath();
        for (const auto* changes : {&implicitWidthChanges, &explicitExtensions}) {
            const auto found = changes->find(input);
            if (found != changes->end() && found->second.width == conn.source.width)
                return found->second.isSigned;
        }
        const auto output = implicitWidthChanges.find(conn.source.fullPath());
        if (output != implicitWidthChanges.end() && output->second.width == conn.dest.width)
            return conn.source.isSigned;
        return {};
    }

    std::unordered_set<std::string> unreadInputs;
    std::unordered_map<std::string, std::string> unreadOutputs; // child port -> local signal
};

} // namespace connect
