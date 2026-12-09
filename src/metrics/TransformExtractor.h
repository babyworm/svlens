#pragma once

#include "TransformGraph.h"

#include <slang/ast/Compilation.h>
#include <slang/ast/Statement.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/LoopStatements.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/text/SourceManager.h>

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace slang::ast {
class AssignmentExpression;
class EvalContext;
} // namespace slang::ast

namespace metrics {

// Builds the transform graph for one top module.
//
// Signals are named by their hierarchical path below the top module
// ("u0.nxt", "gen_lane[2].tmp"), taken from where each symbol is declared,
// so cones follow parent signals into generate blocks and follow
// submodule port connections across instance boundaries.
//
// Procedural blocks are executed symbolically: always_comb / always @*
// targets get mux chains for if/else and case, bounded for loops are
// unrolled, and always_ff (or always @(posedge ...)) registers get their
// next-state expression as the ff_d cone, rooted at the register name.
class TransformExtractor {
public:
    TransformExtractor(slang::ast::Compilation& compilation,
                       const std::string& topModule,
                       int maxForUnroll = 1024);

    TransformGraph extract();

private:
    // The value a procedural block has computed so far for one target.
    struct ProcTarget {
        ValueRef target;      // the assigned signal (with selector, if any)
        ValueRef value;       // where its current value lives
        uint32_t width = 0;
        std::string loc;
        bool blocking = true; // '=' (visible to later reads) vs '<='
    };
    using ProcState = std::map<std::string, ProcTarget>; // by target.canonical()

    struct ProcContext {
        bool sequential = false;  // always_ff: '<=' targets are registers
        bool approximate = false; // e.g. always @(a or b)
        ProcState state;
    };

    void visitScope(const slang::ast::Scope& scope, const std::string& instPath);
    void visitInstance(const slang::ast::InstanceSymbol& inst, const std::string& parentPath,
                       const std::string& childPath);
    void visitInstanceArray(const slang::ast::InstanceArraySymbol& array,
                            const std::string& parentPath, const std::string& arrayPath);

    void processContinuousAssign(const slang::ast::ContinuousAssignSymbol& sym,
                                 const std::string& instPath);
    void processProceduralBlock(const slang::ast::ProceduralBlockSymbol& block,
                                const std::string& instPath);

    // Procedural execution
    void runProcedure(const slang::ast::Statement& body, const std::string& instPath,
                      bool sequential, bool approximate);
    void execStatement(const slang::ast::Statement& stmt, const std::string& instPath);
    void execAssignment(const slang::ast::AssignmentExpression& assign,
                        const std::string& instPath);
    void execConditional(const slang::ast::ConditionalStatement& stmt,
                         const std::string& instPath);
    void execCase(const slang::ast::CaseStatement& stmt, const std::string& instPath);
    void execForLoop(const slang::ast::ForLoopStatement& loop, const std::string& instPath);
    void execUnsupported(const slang::ast::Statement& stmt, const std::string& instPath,
                         const std::string& kind, const std::string& detail);
    void assignTarget(const ValueRef& target, const ValueRef& value, uint32_t width,
                      const std::string& loc, bool blocking);
    ValueRef holdValue(const ProcTarget& entry) const;
    void mergeBranches(const ValueRef& cond, const ProcState& before,
                       const ProcState& ifTrue, const ProcState& ifFalse,
                       const std::string& muxDetail, const std::string& loc);
    void commitProcedure(const ProcContext& ctx);
    void finalizeFlipFlops();
    void keyReadsAtWriteGranularity();

    // Assignment targets inside a statement (whole signals), for constructs
    // that are not executed.
    struct TargetInfo { ValueRef ref; uint32_t width = 0; };
    void collectTargets(const slang::ast::Statement& stmt, const std::string& instPath,
                        std::vector<TargetInfo>& out) const;
    void collectLhsTargets(const slang::ast::Expression& lhs, const std::string& instPath,
                           std::vector<TargetInfo>& out) const;

    // Expressions
    ValueRef decomposeExpr(const slang::ast::Expression& expr, const std::string& instPath);
    ValueRef makeNamedRef(const slang::ast::Expression& expr, const std::string& instPath);
    std::string symbolPath(const slang::ast::Symbol& sym, const std::string& instPath) const;
    std::string selectorText(const slang::ast::Expression& selectExpr);
    bool isConstantExpr(const slang::ast::Expression& expr) const;
    std::optional<int64_t> evalInt(const slang::ast::Expression& expr);
    const ProcTarget* readState(const ValueRef& ref) const;

    // Graph bookkeeping
    uint32_t emit(TransformNode node);
    ValueRef emitTemp(TransformNode node);
    uint32_t recordUnsupported(const std::string& kind, const std::string& detail,
                               const std::string& loc);
    ValueRef unknownValue(uint32_t eventIndex, uint32_t width, const std::string& loc,
                          std::vector<ValueRef> inputs = {});

    std::string sourceLoc(const slang::ast::Expression& expr) const;
    std::string sourceLoc(slang::SourceLocation loc) const;

    slang::ast::Compilation& compilation_;
    std::string topModule_;
    TransformGraph graph_;
    uint32_t tempCounter_ = 0;
    int maxForUnroll_ = 1024;

    ProcContext* proc_ = nullptr;                     // active procedural block
    slang::ast::EvalContext* loopEval_ = nullptr;     // values of active loop variables
    const slang::ast::Expression* compoundLhs_ = nullptr; // LHS of 'x op= y' being built
    const slang::ast::Scope* evalScope_ = nullptr;    // scope for constant evaluation
    int32_t currentEvent_ = -1;                       // nodes emitted now are approximate
    std::set<const slang::ast::Symbol*> pendingLoopVars_;

    // Source file name -> path relative to the working directory.
    mutable std::map<std::string, std::string> relativeFileNames_;

    // Registers: hierarchical name -> Q reference / next-state assignments.
    std::map<std::string, ValueRef> ffQ_;
    std::map<std::string, std::vector<ProcTarget>> ffNext_;

    std::string nextTemp() { return "__t" + std::to_string(tempCounter_++); }
};

} // namespace metrics
