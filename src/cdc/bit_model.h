#pragma once

// The logic that drives each bit of the elaborated design, as a shared graph of
// AND, XOR and MUX nodes over registers and top-level inputs. Bits are resolved
// on demand, through nets, ports and always blocks of any module.
//
// Logic that is not modelled becomes an Opaque leaf instead of being skipped.
// An analysis that lets every such leaf take any value covers the real design.

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace slang::ast {
class Compilation;
class Expression;
class Statement;
class ProceduralBlockSymbol;
class ValueSymbol;
} // namespace slang::ast

namespace sv_cdccheck {

using Bit = uint32_t;          // a node index, with a complement flag in the lowest bit
using Word = std::vector<Bit>; // least significant bit first

class BitGraph {
public:
    static constexpr Bit False = 0, True = 1;

    enum class Kind : uint8_t { Constant, And, Xor, Mux, Register, Input, Opaque, Pending };
    struct Node {
        Kind kind;
        Bit a = 0, b = 0, c = 0; // operands (Mux: a ? b : c); a leaf keeps its leaf number in `a`
    };
    struct Leaf {
        const slang::ast::ValueSymbol* symbol = nullptr; // the signal it stands for, if it has one
        uint32_t bit = 0;                                // its position in that signal
        const char* what = nullptr;                      // Opaque: what is not modelled
        std::shared_ptr<const Word> reads;               // Opaque: the bits it is computed from;
                                                         // null when it can depend on anything
    };
    /// Thrown when the graph outgrows its node limit.
    struct TooLarge : std::runtime_error {
        TooLarge() : std::runtime_error("the logic is too large to model") {}
    };

    BitGraph();

    static Bit invert(Bit x) { return x ^ 1; }
    static bool isConstant(Bit x) { return x < 2; }
    Bit both(Bit a, Bit b);
    Bit either(Bit a, Bit b) { return invert(both(invert(a), invert(b))); }
    Bit differ(Bit a, Bit b);
    Bit choose(Bit condition, Bit yes, Bit no);
    Bit leaf(Kind kind, Leaf leaf);
    /// Prove a Boolean identity over independent leaves, within a small work limit.
    bool alwaysTrue(Bit bit) const;
    /// Independent leaves that can change this bit. No answer if the proof exceeds its budget.
    std::optional<Word> support(Bit bit) const;
    /// Reuse a representative for equal or complementary functions when provable.
    void mergeEquivalent(Word& roots) const;

    const Node& node(Bit x) const { return nodes_[x >> 1]; }
    const Leaf& leafOf(Bit x) const { return leaves_[node(x).a]; }
    static bool isLeaf(const Node& n) { return n.kind >= Kind::Register; }
    size_t size() const { return nodes_.size(); }

private:
    Bit add(Kind kind, Bit a, Bit b, Bit c);
    Bit append(Node node);

    std::vector<Node> nodes_;
    std::vector<Leaf> leaves_;
    std::vector<uint32_t> table_; // open-addressing index of the operator nodes
    size_t operators_ = 0;
};

class BitModel {
public:
    explicit BitModel(slang::ast::Compilation& compilation);
    using ScalarLevels = std::unordered_map<const slang::ast::ValueSymbol*, bool>;
    BitModel(slang::ast::Compilation& compilation, const ScalarLevels& levels);
    // Record case matches before priority masks the later items. The caller
    // owns the set and keeps it alive for the lifetime of this model.
    using CaseMatches = std::unordered_set<Bit>;
    BitModel(slang::ast::Compilation& compilation, CaseMatches& matches);
    // Bind selected primary input bits before any dependent logic is built.
    void bindInputBits(const std::map<std::string, bool>& cases, std::vector<std::string>& names);
    ~BitModel();
    BitModel(const BitModel&) = delete;
    BitModel& operator=(const BitModel&) = delete;

    BitGraph graph;

    // Evaluate a combinational expression with explicit signal bindings.
    // For a validated blocking body, concatenate the named outputs in
    // targets order, starting with the low bit of the first result.
    // This never resolves through a driver or indexes the surrounding design.
    // Unbound signals, unsupported expressions and unknown values give no result.
    // If supplied, the caller must prove every bit appended to requiredTrue
    // using the alias relations of the input bindings before using the result.
    using Bindings = std::unordered_map<const slang::ast::Expression*, Word>;
    struct Block {
        const slang::ast::Statement& body;
        std::span<const slang::ast::Expression* const> targets;
    };
    static Word expression(slang::ast::Compilation& compilation, BitGraph& graph, const slang::ast::Expression& expr,
                           const Bindings& bindings, const Block* block = nullptr, Word* requiredTrue = nullptr);

    /// What an Opaque leaf says about a bit that nothing drives, or an unknown module, and about one
    /// that only clocked blocks drive, but several of them. No logic leads to the last kind.
    static constexpr const char* Undriven = "an undriven signal";
    static constexpr const char* BlackBox = "a module without a definition";
    static constexpr const char* Shared = "a register that several always blocks write";

    /// The events of the clocked always block behind a Register leaf. A clock gate made of a latch
    /// and an AND is not a clock of its own.
    struct Clocking {
        Bit edge = BitGraph::False;               // rises at the active clock edge, in front of the gates
        Bit gate = BitGraph::True;                // whether the gates pass that edge, by the values before it
        std::vector<std::pair<Bit, Bit>> latches; // of these gates: the Opaque leaf that it holds, what it reads
        std::vector<Bit> controls;                // asynchronous set, clear or load, true while active
        Bit runs = BitGraph::True;                // whether the body runs: the clock's `iff`, or an active control
        const char* problem = nullptr;            // why the block does not have one clock
        const slang::ast::ProceduralBlockSymbol* block = nullptr;
        bool negative_event = false;
        const slang::ast::ValueSymbol* event_symbol = nullptr; // RTL pin before clock aliases and gates are folded
    };
    const Clocking& clocking(Bit leaf);
    /// The same for a clocked always block, also for one whose registers are too wide to model.
    const Clocking& clocking(const slang::ast::ProceduralBlockSymbol& block);

    /// What a register bit holds after a clock edge. Reads the asynchronous controls as levels.
    Bit next(Bit leaf);

    /// The same for an edge that the clock gates pass.
    Bit ungated(Bit leaf);

    /// The bits an Opaque leaf is computed from, or null when they are unknown.
    const Word* reads(Bit leaf);

    /// The bits of all the signals that can decide about some Opaque leaves: what these are computed from or, where that
    /// is unknown, what the drivers of their signals name, also at the pins of a gate or of a module without a
    /// definition. Registers whose block has a problem count too. Empty when other signals can decide as well.
    std::optional<Word> sources(const Word& leaves);

    /// All signals named by the drivers of a latch's stored value.
    /// Empty if the leaf is not a latch or its dependencies are incomplete.
    std::optional<Word> latchSources(Bit leaf);

    /// Whether an `initial` block that waits writes the signal of a register bit, which then can change at any time.
    bool startsLate(Bit leaf);

    /// The declared or `initial` value of a register bit, if it is a constant.
    std::optional<bool> initial(Bit leaf);

    /// Only a bit without an initializer can take an independent power-up value.
    bool freeAtPowerUp(Bit leaf) const;

    /// The value of a net or variable outside its always block. Empty when its
    /// type has no fixed layout or it is too wide.
    Word value(const slang::ast::ValueSymbol& symbol);

    /// Whether the full word resolves to inputs, constants and registers within the node budget.
    bool resolved(const slang::ast::ValueSymbol& symbol, size_t budget);
    /// Whether no use of these register bits can reach the clock, gate or D input of a register bit, even if the uses
    /// settle separately. Asynchronous controls count as inactive. False when the logic is not fully known.
    bool unaffectedBy(const Word& bits, Bit leaf, size_t& steps);
    /// Those of the register bits that the clock, gate, controls or D input of a register bit read. All of them when the
    /// logic is not fully known.
    Word readBy(Bit leaf, const Word& bits);

    /// Resolve an expression through its RTL drivers. Unsupported expressions give no result.
    Word value(const slang::ast::Expression& expr);

    /// The bits of its variable that a write to `target` can reach: an index that varies
    /// selects any element.
    std::vector<bool> written(const slang::ast::Expression& target);

    /// The select that names one bit of a signal, such as "[3]", ".valid" or "[2][0]".
    /// Empty for a one-bit signal.
    static std::string selectOf(const slang::ast::ValueSymbol& symbol, uint32_t bit);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sv_cdccheck
