#pragma once

#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"
#include "slang/ast/expressions/AssignmentExpressions.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace slang::ast {
class CallExpression;
class ConditionalStatement;
class InstanceSymbol;
class PortConnection;
class RootSymbol;
class Symbol;
class SubroutineSymbol;
class ValueSymbol;
class EvalContext;
class GenerateBlockSymbol;
} // namespace slang::ast

namespace sv_cdccheck {

/// Extract signal name from a NamedValueExpression
std::string extractSignalName(const slang::ast::Expression& expr);

/// The signal of the interface that a modport port stands for, and any other symbol itself. A port
/// that the modport defines by an expression also stays: see modportValue().
const slang::ast::ValueSymbol& canonicalSignal(const slang::ast::ValueSymbol& symbol);

/// What `expr` stands for in the interface if it names a modport port that has an expression, as in
/// `.valid(pair[1])`, and null otherwise.
const slang::ast::Expression* modportValue(const slang::ast::Expression& expr);

/// The signal that `expr` is a name or a path of (canonicalSignal), also through throughGetters(), null for any
/// other expression.
const slang::ast::ValueSymbol* namedSignal(const slang::ast::Expression& expr);

/// What a call of a function without arguments that only returns a value stands for, or `expr` itself.
/// `scope` gets the scope of the function whose text has that value.
const slang::ast::Expression& throughGetters(const slang::ast::Expression& expr,
                                             const slang::ast::Scope** scope = nullptr);

/// What a port of `child` is connected to: PortConnection::getExpression(), but an element of an instance array has
/// the bits that IEEE 1800-2017 23.3.3.5 gives it. slang gives it others if the array has dimensions of different
/// sizes or the connection is a struct, and it also cuts the function arguments and pattern items in a connection.
const slang::ast::Expression* connectionOf(const slang::ast::InstanceSymbol& child,
                                           const slang::ast::PortConnection& conn);

/// Whether a write target or a clock names its signal by a path, such as `bus.valid` or `u_sync.q`.
/// The name of a target (AssignInfo::lhs_name) is then its full path.
bool namedByPath(const slang::ast::Expression& expr);

/// The signal that a write target names under its selects and members (canonicalSignal).
const slang::ast::ValueSymbol* targetSignal(const slang::ast::Expression& target);

/// The path of the register that a block in the scope at `path` writes as `name`.
std::string registerPath(const std::string& path, const std::string& name, const slang::ast::Expression& target);

/// The path segment of an instantiated generate block, spelled as slang's
/// getHierarchicalPath() spells it: the label (`g_a`), a loop entry's label
/// and index (`g_a[0]`), or the LRM's `genblk<n>` for an unlabeled block.
std::string generateBlockName(const slang::ast::GenerateBlockSymbol& block);

/// What a function call reads: its arguments and the expression of a `with`
/// clause, or nothing for a system function that only asks about its
/// argument's type or shape ($bits, $size, $left, ...).
std::vector<const slang::ast::Expression*> callReads(const slang::ast::CallExpression& call);

/// The variables a call's inout arguments pass in. slang wraps each such
/// actual in an lvalue argument assignment, which reads nothing itself.
std::vector<const slang::ast::Expression*> inoutReads(const slang::ast::CallExpression& call);

/// A dynamic index (a select's selector or bound) and the constant a call's
/// arguments give it.
using FixedIndex = std::pair<const slang::ast::Expression*, int32_t>;

/// One read in a called subroutine's body: the expression, and the dynamic
/// indices in it that the call's constant arguments fix.
struct BodyRead {
    const slang::ast::Expression* expr = nullptr;
    std::vector<FixedIndex> fixed;
};

/// The reads of module signals in the body of the user function or task a
/// call runs, and in the bodies of those it calls in turn: a function's
/// result can depend on them as on its arguments. Its arguments and locals
/// are not module signals. A read behind a dynamic index reads the whole
/// signal, unless the index is fixed by constant arguments (`rd(3)` with
/// `return q[k];` reads q[3]: see FixedIndices). Only a subroutine declared
/// in a module or interface is read; one of a package or class gives none.
std::vector<BodyRead> subroutineReads(const slang::ast::CallExpression& call);

/// The arms of `stmt` that can run: one or none if its condition is constant.
std::vector<const slang::ast::Statement*> liveArms(const slang::ast::ConditionalStatement& stmt);

/// A variable that a called routine writes by its name, or as an argument: then `target` is the argument.
struct CallWrite {
    const slang::ast::ValueSymbol* symbol;
    const slang::ast::Expression* target;
};
/// What the routines called in `stmt`, and those that they call, write. With `lost`, only for the calls that
/// svlens does not expand, whose writes collectAssignments() does not have.
std::vector<CallWrite> writtenByCalls(const slang::ast::Statement& stmt, bool lost);

/// The routine that keeps `symbol`, a local or argument, between its calls and gives it a value.
const slang::ast::SubroutineSymbol* staticOwner(const slang::ast::Symbol& symbol);

/// While alive, the selects in selectedIndices() (and so the bits a read
/// names) take these indices as the given constants.
class FixedIndices {
public:
    explicit FixedIndices(std::span<const FixedIndex> fixed);
    ~FixedIndices();
    FixedIndices(const FixedIndices&) = delete;
    FixedIndices& operator=(const FixedIndices&) = delete;

private:
    std::span<const FixedIndex> saved_;
};

struct SubroutineReadsCacheData;
struct TaskLimit;

/// While alive, subroutineReads() keeps what it finds per subroutine and per
/// call. Install one around the analysis of one compilation; without one,
/// every call walks its subroutine bodies again.
class SubroutineReadsCache {
public:
    explicit SubroutineReadsCache(bool deepTasks = false);
    ~SubroutineReadsCache();
    SubroutineReadsCache(const SubroutineReadsCache&) = delete;
    SubroutineReadsCache& operator=(const SubroutineReadsCache&) = delete;
    std::span<const TaskLimit> taskLimits() const;
    /// Adds the calls outside a call statement whose function writes a signal, and the reads of a static
    /// local from outside its routine. No other pass sees these writes and values.
    void noteLostEffects(const slang::ast::RootSymbol& root);

private:
    std::unique_ptr<SubroutineReadsCacheData> data_;
    SubroutineReadsCacheData* saved_;
};

/// Raw elaboration order. Indexed array patterns use increasing numeric indices.
std::span<const slang::ast::Expression* const> positionalOperands(const slang::ast::Expression& expr);

/// A write target that is a list of targets: a concatenation, an assignment pattern or a stream.
struct TargetList {
    std::vector<const slang::ast::Expression*> parts; ///< in source order, none for any other target
    bool ordered = true;                              ///< each part takes the bits at its place, as in a concatenation
};
TargetList targetList(const slang::ast::Expression& target);

/// Collect all referenced signal names from an expression (RHS of assignment).
/// Handles NamedValue, HierarchicalValue, UnaryOp, BinaryOp, ConditionalOp,
/// Concatenation, ElementSelect, RangeSelect, Conversion, the arguments a
/// function call reads (callReads) and the module signals its body reads
/// (subroutineReads).
void collectReferencedSignals(const slang::ast::Expression& expr,
                              std::vector<std::string>& signals);

/// A branch or a loop around a statement.
struct BlockStep {
    const slang::ast::Statement* statement;
    const slang::ast::Statement* arm; ///< the branch that is taken, null for a loop
    bool repeats = false;             ///< a loop that can have more than one pass
    bool operator==(const BlockStep&) const = default;
};

/// Per-variable assignment info: LHS variable name + all RHS signal names
struct AssignInfo {
    std::string lhs_name; ///< a full path if namedByPath(*target)
    std::vector<std::string> rhs_signals;
    /// The LHS expression naming the target (the variable, member, bit or
    /// slice written) and the value written to it: the RHS, or its slice
    /// when an LHS concatenation pairs with an RHS concatenation.
    const slang::ast::Expression* target = nullptr;
    const slang::ast::Expression* value = nullptr;
    const slang::ast::AssignmentExpression* assignment = nullptr;
    std::vector<const slang::ast::Expression*> guards;
    size_t body_guards = 0; // how many of them, the first ones, are conditions in a called task
    std::vector<const slang::ast::Expression*> jumps; // those of the jumps (break, ...) that can skip the write
    bool skippable = false;                           // such a jump exists, perhaps without a condition
    // Only a true if-arm proves its predicate at the point of a write.
    std::vector<const slang::ast::Expression*> required;
    const slang::ast::Statement* outer_choice = nullptr;
    const slang::ast::Statement* outer_arm = nullptr;
    bool used_in_call = false;                        // blocking result already substituted into the same call
    bool in_loop = false;                             // one that repeats
    bool fixed_case = false;                          // the arm of a constant case inside the loop, if any
    const slang::ast::Statement* statement = nullptr; // reads all of its inputs before it writes
    std::vector<BlockStep> path;                      // innermost first
    bool reads_counter = false; // of a loop that can end early: `guards` then decide the value, too
    // Only inside collectAssignments(): the header of a loop gives its counter a first or the next value.
    enum class Header { None, Start, Step } header = Header::None;
};

/// Where an always block reads signals, and in which expressions.
struct BlockRead {
    const slang::ast::Statement* statement;
    std::span<const BlockStep> path;
    std::vector<const slang::ast::Expression*> expressions;
};
/// The value and the indices that a write reads, but not its conditions.
BlockRead readBy(const AssignInfo& write);
/// The conditions of the branch or loop at `write.path[step]`, which are read before anything in it
/// runs.
BlockRead conditionsOf(const AssignInfo& write, size_t step);

/// What a read finds of an earlier write to the same variable: nothing, because it is in another
/// branch or in the same statement, perhaps the value written, or nothing but that value.
enum class Reach { None, Some, All };
Reach reaches(const AssignInfo& write, const BlockRead& read);

/// Whether `write` happens each time the block gets to `read`, and each pass of the loops around it
/// takes a part of the variable that no other pass takes.
bool fillsPart(const AssignInfo& write, const BlockRead& read);

/// Whether a read can find what `write` stored in an earlier pass of a loop around both. It cannot
/// if each pass writes its own element and the read takes the same one.
bool reachesNextPass(const AssignInfo& write, const BlockRead& read);

/// The variable that a write target is a part of: targetSignal(), or what that modport port names a
/// part of.
const slang::ast::ValueSymbol* writtenVariable(const slang::ast::Expression& target);

/// The variables that count the passes of a `for` or `foreach` loop.
std::vector<const slang::ast::ValueSymbol*> loopCounters(const slang::ast::Statement& stmt);
/// What decides how often a loop runs, except for constants and its own counters, unless its body moves one.
std::vector<const slang::ast::Expression*> loopLimits(const slang::ast::Statement& stmt);
/// The variables that count the passes of the loops around a write.
std::vector<const slang::ast::ValueSymbol*> loopCounters(const AssignInfo& write);

/// The body of a loop, null for any other statement.
const slang::ast::Statement* loopBody(const slang::ast::Statement& stmt);

/// The assignments that `expr` makes, in the order in which it makes them: `t = a` before the rest of
/// `q <= (t = a)`. The outputs of a call are not among them: see splitCallOutputs(). `s <<= 1` is one that
/// slang has not made, `s = s << 1`. slang has none for `count++`: it gets one that reads the count.
/// `guards` gets for each what decides whether it happens, as `a` in `a && (t = b)`.
std::vector<const slang::ast::AssignmentExpression*>
assignmentsIn(const slang::ast::Expression& expr,
              std::vector<std::vector<const slang::ast::Expression*>>* guards = nullptr);
/// slang visits a declaration in a block without the initializer that runs there.
void visitInitializer(const auto& declaration, auto& visitor) {
    const auto* init = declaration.symbol.getInitializer();
    if (init && declaration.symbol.lifetime == slang::ast::VariableLifetime::Automatic)
        init->visit(visitor);
}
/// The indices in a write target, each variable inside them being read.
std::vector<const slang::ast::Expression*> indicesOf(const slang::ast::Expression& target);

/// Register writes of a task or void function, or of a blocking assignment
/// from a local automatic function. Shared blocking effects must be unconditional.
const slang::ast::Statement* taskRegisterWrites(const slang::ast::Expression& expr);

/// The register writes of the one call that `stmt` consists of, else `stmt` itself.
const slang::ast::Statement& calledBody(const slang::ast::Statement& stmt);

/// A module task consisting of one nonblocking register copy, with the actual argument substituted.
/// Returns null if the call cannot be treated as an ordinary assignment at the call site.
const slang::ast::AssignmentExpression* taskRegisterCopy(const slang::ast::Expression& expr);

/// Collect assignments from a statement tree. For each assignment LHS = RHS,
/// records which signals the RHS references. Follows blocks, if/else, case
/// items (and default) and loop bodies, and the initializers of automatic
/// variables, which run each time. What limits a loop, or makes a jump skip
/// the assignment, is one of its conditions. With `headers`, also those that the header of a loop makes.
void collectAssignments(const slang::ast::Statement& stmt, std::vector<AssignInfo>& assignments, bool headers = false);

/// Whether an always block declares it. Its path can also be that of a register outside the block.
bool isBlockLocal(const slang::ast::ValueSymbol& symbol);

/// Variables that the block only uses as temporaries: each run writes them, with blocking
/// assignments, before it reads them. They are registers if something else reads them.
struct BlockTemporaries {
    std::vector<const slang::ast::ValueSymbol*> known;
    /// If each run of the branch with all of their uses, null for the block itself, writes all of their bits.
    std::unordered_map<const slang::ast::ValueSymbol*, const slang::ast::Statement*> if_filled;
};
BlockTemporaries blockTemporaries(std::span<const AssignInfo> writes);

/// {tail, pipe} <= {pipe, input}, with two or more complete words in pipe.
struct PackedShift {
    const slang::ast::Expression* tail;
    const slang::ast::Expression* pipe;
    const slang::ast::Expression* previous;
    int stages;
};
std::optional<PackedShift> packedShift(const slang::ast::AssignmentExpression& assign);

/// Split an Assignment expression into one (lhs_name, rhs_signals) pair per
/// LHS sub-target and invoke `emit` for each. Handles three LHS kinds:
///   - NamedValue: emits one pair with the full RHS fanin.
///   - Concatenation paired with a same-arity / width-matching RHS
///     concatenation: emits per-position pairs (each LHS slice gets only
///     its matching RHS slice's fanin -- avoids the false direct edge
///     that a full-fanin broadcast would introduce in the ZipCPU
///     `{wq2,wq1} <= {wq1,rgray}` 2-FF idiom).
///   - PackedShift: only the previous pipe value feeds the tail.
///   - Concatenation in any other shape (RHS not a concat, or arity /
///     widths mismatch): broadcasts the full RHS fanin to each LHS
///     operand.
/// Other LHS kinds (ElementSelect, RangeSelect, ...) are silently skipped.
void splitAssignmentByLHS(
    const slang::ast::AssignmentExpression& assign,
    const std::function<void(std::string, std::vector<std::string>)>& emit);

/// splitAssignmentByLHS that also passes, for each target, the LHS
/// expression naming it (the variable, member, bit or slice written) and the
/// RHS expression feeding it alone: the RHS or its positional slice, and
/// nullptr when one RHS is broadcast over several targets.
void splitAssignmentTargets(
    const slang::ast::AssignmentExpression& assign,
    const std::function<void(std::string, std::vector<std::string>, const slang::ast::Expression& target,
                             const slang::ast::Expression* rhs)>& emit);

/// The value a subroutine body leaves in @p target (its return value
/// variable or an output argument) when that is one value whatever path
/// the body takes, a local holding a plain copy of another value standing
/// for that value. The body may declare and assign its locals, arguments
/// and return value, branch on if and case, and return at its end. A
/// variable written any other way (in a loop, partly, as a nested call's
/// output) has no known value; a return inside a branch or a loop leaves
/// every variable unknown. nullptr for an unknown target, one never
/// assigned, or one assigned under a condition.
const slang::ast::Expression* subroutineResult(const slang::ast::SubroutineSymbol& sub,
                                               const slang::ast::ValueSymbol& target);

/// What a task or void function call reads where it stands for the value
/// of output arguments splitCallOutputs could not follow: the arguments and
/// module signals that reach those outputs.
struct TaskOutputReads {
    std::vector<const slang::ast::Expression*> arguments;
    /// The module signals whose body reads are kept; nullopt keeps them all.
    std::optional<std::vector<const slang::ast::Symbol*>> signals;
    /// Whether @p read, one of subroutineReads(call), is kept.
    bool keeps(const slang::ast::Expression& read) const;
};

/// For a task or void function call, what it reads as the value of the
/// output CallOutputScope names, or else of every output it stands for;
/// nullopt for any other call, or when those outputs can read everything
/// (callReads and subroutineReads apply).
std::optional<TaskOutputReads> taskOutputReads(const slang::ast::CallExpression& call);

/// While alive, taskOutputReads gives what reaches @p output, an output
/// argument (lvalue argument) of the call read, alone.
class CallOutputScope {
public:
    explicit CallOutputScope(const slang::ast::AssignmentExpression* output);
    ~CallOutputScope();
    CallOutputScope(const CallOutputScope&) = delete;
    CallOutputScope& operator=(const CallOutputScope&) = delete;

private:
    const slang::ast::AssignmentExpression* saved_;
};

/// splitAssignmentTargets for the output arguments of a task or function
/// called as a statement. Each output is written once per value its body
/// can leave in it (an if or case gives several, each with the conditions
/// it depends on as `guards`), in the caller's terms: a constant, the
/// actual of an input argument, or a read of module signals the body does
/// not write. An unknown value (see subroutineResult), or one computed from
/// the body's arguments or locals, writes the output with the whole call:
/// what taskOutputReads gives for it.
void splitCallOutputs(
    const slang::ast::CallExpression& call,
    const std::function<void(const slang::ast::AssignmentExpression& output, std::string lhs_name,
                             std::vector<std::string> rhs_signals, const slang::ast::Expression& target,
                             const slang::ast::Expression& value,
                             std::span<const slang::ast::Expression* const> guards)>& emit);

/// True when @p expr copies one signal unchanged: a variable, net or struct
/// member reference, or one constant-index bit of it, through
/// width-preserving conversions only. Any operator, slice or dynamic index
/// is logic and gives false. With @p eval, an index is constant when it
/// evaluates there (a loop variable the caller has bound counts).
bool isPlainCopy(const slang::ast::Expression& expr, slang::ast::EvalContext* eval = nullptr);

/// Bits [lsb, lsb + width) of a `total`-bit packed value, counted from its
/// least significant bit.
struct BitSpan {
    int64_t lsb = 0;
    int64_t width = 0;
    int64_t total = 0;
    bool operator==(const BitSpan&) const = default;
};

/// The bits @p expr names in its variable: all of a packed variable, net or
/// struct member reference, or the part a constant-index bit, element or
/// simple constant slice of one selects (selects may nest). nullopt for a
/// dynamic index, an indexed part-select, an operator or an unpacked type.
/// @p eval as for isPlainCopy.
std::optional<BitSpan> constantBitSpan(const slang::ast::Expression& expr, slang::ast::EvalContext* eval = nullptr);

/// True when writing @p rhs to @p target copies one signal unchanged: a
/// whole variable or member fed by a plain copy (isPlainCopy), or bits of a
/// variable fed by the bits at the same positions of an equally wide value
/// (`q[1] <= d[1]`, `q[3:2] <= d[3:2]`). A bit swap, a shift or a resize is
/// not a copy. @p eval as for isPlainCopy.
bool copiesUnchanged(const slang::ast::Expression& target, const slang::ast::Expression& rhs,
                     slang::ast::EvalContext* eval = nullptr);

} // namespace sv_cdccheck
