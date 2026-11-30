#include "lint/LintRules.h"

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/Compilation.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/Statement.h>
#include <slang/ast/TimingControl.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/LoopStatements.h>
#include <slang/ast/statements/MiscStatements.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/ParameterSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/symbols/SubroutineSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <slang/syntax/AllSyntax.h>
#include <slang/syntax/SyntaxTree.h>
#include <slang/syntax/SyntaxVisitor.h>
#include <slang/text/SourceManager.h>

#include <fmt/core.h>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Style rules (svlint / Verible / Verilator / Icarus) that point at real
// defect risk rather than pure formatting:
//   legacy-always            plain `always` where always_comb/always_ff fits
//   implicit-static-subroutine  module/package function or task with implicit
//                            static lifetime and shared storage
//   body-parameter           `parameter` outside a parameter port list
//   parameter-in-package     `parameter` (not localparam) in a package
//   eventlist-comma-always-ff  always_ff event list separated by ',' not 'or'
//   parameter-no-default     parameter port without a default value
//   unit-scope-declaration   declaration in the $unit compilation-unit scope
//   default-nettype-leak     `default_nettype left non-wire at end of file
//   macro-string-paste       `` token paste inside a plain "..." macro string
//   misindent                statement indented like a missing begin/end body
//   interface-port-no-modport  interface port with no modport on either side
//   system-function-name     user subroutine shadowing a $system function name
//   assert-action-side-effect  assertion action block modifies design state
//   disable-fork-label       `disable <fork label>` instead of `disable fork`
//   unique0-priority         unique0 / priority-without-default qualifiers
//   sequential-block-in-always-{comb,ff,latch}  begin/end inside always_comb/ff/latch
//   loop-in-always-{comb,ff,latch}  loop statement inside always_comb/ff/latch
//   input-without-var / output-without-var  ANSI or non-ANSI port without `var`
//   inout-without-tri        inout port not declared `tri`
// The last four families follow svlint's definitions. The port-`var` rules fire
// on thousands of ports in a large design, so they are reported once per
// module (first site, with the module's occurrence count).

namespace connect {

namespace {

using namespace slang;
using namespace slang::ast;
using namespace slang::syntax;
using slang::parsing::TokenKind;

class Reporter {
public:
    explicit Reporter(const SourceManager& sm) : sm_(sm) {}

    void report(const std::string& rule, const std::string& scope, const std::string& name, SourceLocation location,
                std::string detail) {
        // The same definition elaborates once per instance; keep one finding per site.
        if (location.valid() && !seen_.insert({rule, location}).second)
            return;
        issues_.push_back(makeLintIssue(rule, scope, name, location, std::move(detail)));
    }

    const SourceManager& sm() const { return sm_; }
    std::vector<Issue> take() { return std::move(issues_); }

private:
    const SourceManager& sm_;
    std::set<std::pair<std::string, SourceLocation>> seen_;
    std::vector<Issue> issues_;
};

bool isSubroutineSyntax(const SyntaxNode* syntax) {
    return syntax && (syntax->kind == SyntaxKind::FunctionDeclaration || syntax->kind == SyntaxKind::TaskDeclaration);
}

// True when the subroutine lives where the default lifetime is static and no
// `automatic`/`static` keyword was written (classes default to automatic).
bool isImplicitlyStatic(const SubroutineSymbol& sub) {
    if (sub.defaultLifetime != VariableLifetime::Static || sub.flags.has(MethodFlags::DPIImport))
        return false;
    const auto* syntax = sub.getSyntax();
    if (!isSubroutineSyntax(syntax))
        return false;
    const auto& proto = *syntax->as<FunctionDeclarationSyntax>().prototype;
    if (proto.lifetime.kind != TokenKind::Unknown)
        return false;
    for (const Scope* scope = sub.getParentScope(); scope; scope = scope->asSymbol().getParentScope()) {
        const auto kind = scope->asSymbol().kind;
        if (kind == SymbolKind::ClassType || kind == SymbolKind::GenericClassDef)
            return false;
        if (kind == SymbolKind::InstanceBody || kind == SymbolKind::Package || kind == SymbolKind::CompilationUnit)
            break;
    }
    return true;
}

const VariableSymbol* firstLocalVariable(const Scope& scope, const SubroutineSymbol& sub) {
    for (const auto& member : scope.members()) {
        // Loop variables and `automatic` locals are per-call even in a static subroutine.
        if (member.kind == SymbolKind::Variable && &member != sub.returnValVar &&
            member.as<VariableSymbol>().lifetime == VariableLifetime::Static)
            return &member.as<VariableSymbol>();
        if (member.kind == SymbolKind::StatementBlock) {
            if (const auto* nested = firstLocalVariable(member.as<StatementBlockSymbol>(), sub))
                return nested;
        }
    }
    return nullptr;
}

const ParameterDeclarationSyntax* parameterDeclaration(const Symbol& param) {
    const auto* syntax = param.getSyntax();
    if (!syntax || !syntax->parent || syntax->parent->kind != SyntaxKind::ParameterDeclaration)
        return nullptr;
    return &syntax->parent->as<ParameterDeclarationSyntax>();
}

bool inParameterPortList(const SyntaxNode& node) {
    for (const auto* parent = node.parent; parent; parent = parent->parent) {
        if (parent->kind == SyntaxKind::ParameterPortList)
            return true;
        if (parent->kind == SyntaxKind::ParameterDeclarationStatement)
            return false;
    }
    return false;
}

bool hasNestedTiming(const Statement& body) {
    bool timed = false;
    auto visitor = makeVisitor(
        [&](auto&, const TimedStatement&) { timed = true; }, [&](auto&, const WaitStatement&) { timed = true; },
        [&](auto&, const WaitForkStatement&) { timed = true; }, [&](auto&, const WaitOrderStatement&) { timed = true; },
        [&](auto&, const EventTriggerStatement&) { timed = true; });
    body.visit(visitor);
    return timed;
}

// Collects the edge kinds of an event control; false on non-event controls.
bool eventEdges(const TimingControl& timing, bool& anyEdge, bool& anyLevel) {
    switch (timing.kind) {
    case TimingControlKind::ImplicitEvent:
        anyLevel = true;
        return true;
    case TimingControlKind::SignalEvent: {
        const auto& signal = timing.as<SignalEventControl>();
        // `@(ev)` on a named event is a synchronization point, not a sensitivity list.
        if (signal.expr.type->isEvent())
            return false;
        (signal.edge == EdgeKind::None ? anyLevel : anyEdge) = true;
        return true;
    }
    case TimingControlKind::EventList:
        for (const auto* event : timing.as<EventListControl>().events) {
            if (!event || !eventEdges(*event, anyEdge, anyLevel))
                return false;
        }
        return true;
    default:
        return false;
    }
}

// First assignment/increment inside an assertion action block.
const Expression* firstSideEffect(const Statement& action) {
    const Expression* found = nullptr;
    auto visitor = makeVisitor(
        [&](auto& self, const AssignmentExpression& expr) {
            if (!found)
                found = &expr;
            self.visitDefault(expr);
        },
        [&](auto& self, const UnaryExpression& expr) {
            const auto op = expr.op;
            if (!found && (op == UnaryOperator::Preincrement || op == UnaryOperator::Predecrement ||
                           op == UnaryOperator::Postincrement || op == UnaryOperator::Postdecrement))
                found = &expr;
            self.visitDefault(expr);
        });
    action.visit(visitor);
    return found;
}

// True when a case without default lists every value of a 2-state-sized
// selector (up to 16 bits), so no value can go unmatched.
bool caseFullyEnumerated(const CaseStatement& stmt, const Symbol* anchor) {
    const auto width = stmt.expr.type->getBitWidth();
    if (!anchor || !anchor->getParentScope() || width == 0 || width > 16 ||
        stmt.condition != CaseStatementCondition::Normal)
        return false;
    EvalContext ctx(*anchor);
    std::set<uint64_t> values;
    for (const auto& item : stmt.items) {
        for (const auto* expr : item.expressions) {
            const auto value = expr->eval(ctx);
            if (!value.isInteger() || value.integer().hasUnknown())
                return false;
            const auto raw = value.integer().as<uint64_t>();
            if (!raw)
                return false;
            values.insert(*raw);
        }
    }
    return values.size() == (size_t(1) << width);
}

bool caseHasDefault(const Statement& stmt, const Symbol* anchor) {
    if (stmt.kind == StatementKind::Case) {
        const auto& cs = stmt.as<CaseStatement>();
        return cs.defaultCase != nullptr || caseFullyEnumerated(cs, anchor);
    }
    if (stmt.kind == StatementKind::PatternCase)
        return stmt.as<PatternCaseStatement>().defaultCase != nullptr;
    if (stmt.kind == StatementKind::Conditional) {
        // Follow the `else if` chain to its final branch.
        const Statement* current = &stmt;
        while (current->kind == StatementKind::Conditional) {
            const auto* ifFalse = current->as<ConditionalStatement>().ifFalse;
            if (!ifFalse)
                return false;
            current = ifFalse;
        }
        return true;
    }
    return true;
}

// ---- elaborated-design rules --------------------------------------------------

class DesignVisitor : public ASTVisitor<DesignVisitor, true, false> {
public:
    DesignVisitor(Compilation& compilation, Reporter& reporter) : compilation_(compilation), reporter_(reporter) {}

    void setScope(std::string scope) { scope_ = std::move(scope); }

    void flushPackageParameters() {
        if (packageParams_.empty())
            return;
        const auto& first = *packageParams_.front();
        const std::string name(first.name);
        const size_t count = packageParams_.size();
        reporter_.report("parameter-in-package", scope_, name, first.location,
                         count == 1 ? fmt::format("'parameter {}' in a package cannot be overridden; declare "
                                                  "package constants as localparam",
                                                  name)
                                    : fmt::format("{} package constants (first: '{}') are declared 'parameter' "
                                                  "but cannot be overridden; declare them as localparam",
                                                  count, name));
        packageParams_.clear();
    }

    void handle(const InstanceSymbol& instance) {
        const auto saved = scope_;
        scope_ = scope_.empty() ? std::string(instance.name) : scope_ + "." + std::string(instance.name);
        visitDefault(instance);
        scope_ = saved;
    }

    void handle(const GenerateBlockSymbol& block) {
        if (!block.isUninstantiated)
            visitDefault(block);
    }

    void handle(const ProceduralBlockSymbol& block) {
        if (block.procedureKind == ProceduralBlockKind::Always && !block.isFromAssertion)
            checkLegacyAlways(block);
        if (block.procedureKind == ProceduralBlockKind::AlwaysFF)
            checkEventListComma(block);
        const auto* saved = anchor_;
        anchor_ = &block;
        visitDefault(block);
        anchor_ = saved;
    }

    void handle(const SubroutineSymbol& sub) {
        checkSubroutine(sub);
        const auto* saved = anchor_;
        anchor_ = &sub;
        visitDefault(sub);
        anchor_ = saved;
    }

    void handle(const ParameterSymbol& param) {
        checkParameter(param, param.isPortParam(), param.isLocalParam());
        visitDefault(param);
    }

    void handle(const TypeParameterSymbol& param) {
        checkParameter(param, param.isPortParam(), param.isLocalParam());
        visitDefault(param);
    }

    void handle(const InterfacePortSymbol& port) {
        checkInterfacePort(port);
        visitDefault(port);
    }

    void handle(const ImmediateAssertionStatement& stmt) {
        checkAssertionActions(stmt.ifTrue, stmt.ifFalse);
        visitDefault(stmt);
    }

    void handle(const ConcurrentAssertionStatement& stmt) {
        checkAssertionActions(stmt.ifTrue, stmt.ifFalse);
        visitDefault(stmt);
    }

    void handle(const DisableStatement& stmt) {
        if (stmt.target.kind == ExpressionKind::ArbitrarySymbol) {
            const auto& target = *stmt.target.as<ArbitrarySymbolExpression>().symbol;
            if (target.kind == SymbolKind::StatementBlock &&
                target.as<StatementBlockSymbol>().blockKind != StatementBlockKind::Sequential)
                reporter_.report("disable-fork-label", scope_, std::string(target.name), stmt.sourceRange.start(),
                                 fmt::format("'disable {}' names a fork block; it kills every process "
                                             "started from that label (in all activations), not just this "
                                             "fork's children; use 'disable fork'",
                                             std::string(target.name)));
        }
        visitDefault(stmt);
    }

    void handle(const CaseStatement& stmt) {
        checkQualifier(stmt, stmt.check, "case");
        visitDefault(stmt);
    }

    void handle(const PatternCaseStatement& stmt) {
        checkQualifier(stmt, stmt.check, "case");
        visitDefault(stmt);
    }

    void handle(const ConditionalStatement& stmt) {
        checkQualifier(stmt, stmt.check, "if");
        visitDefault(stmt);
    }

private:
    Compilation& compilation_;
    Reporter& reporter_;
    std::string scope_;
    std::vector<const Symbol*> packageParams_;
    const Symbol* anchor_ = nullptr; // enclosing procedure, for constant evaluation

    void checkLegacyAlways(const ProceduralBlockSymbol& block) {
        const auto& body = block.getBody();
        if (body.kind != StatementKind::Timed)
            return;
        const auto& timed = body.as<TimedStatement>();
        bool anyEdge = false;
        bool anyLevel = false;
        if (!eventEdges(timed.timing, anyEdge, anyLevel) || hasNestedTiming(timed.stmt))
            return; // testbench-style process with delays or waits
        std::string detail;
        if (anyEdge)
            detail = "edge-triggered logic uses a plain 'always'; use always_ff so tools enforce a single clocked "
                     "event control and flop-only, single-process drivers";
        else if (timed.timing.kind == TimingControlKind::ImplicitEvent)
            detail = "'always @*' is used for combinational logic; use always_comb, which also runs at time zero, "
                     "is checked for latches and multiple drivers, and is not sensitive to whole arrays/vectors "
                     "it only partially reads";
        else
            detail = "level-sensitive 'always @(...)' list; use always_comb (or always_latch) so an incomplete "
                     "sensitivity list cannot cause a simulation/synthesis mismatch";
        reporter_.report("legacy-always", scope_, "always", block.location, std::move(detail));
    }

    // svlint eventlist_comma_always_ff: `@(posedge clk, negedge rst_n)`
    // is legal but the clock/reset list should read `or`, as in every
    // synthesis template.
    void checkEventListComma(const ProceduralBlockSymbol& block) {
        const auto* syntax = block.getSyntax();
        if (!syntax || syntax->kind != SyntaxKind::AlwaysFFBlock)
            return;
        const auto& statement = *syntax->as<ProceduralBlockSyntax>().statement;
        if (statement.kind != SyntaxKind::TimingControlStatement)
            return;
        const auto& control = *statement.as<TimingControlStatementSyntax>().timingControl;
        if (control.kind != SyntaxKind::EventControlWithExpression)
            return;
        const SyntaxNode* expr = control.as<EventControlWithExpressionSyntax>().expr;
        while (expr && expr->kind == SyntaxKind::ParenthesizedEventExpression)
            expr = expr->as<ParenthesizedEventExpressionSyntax>().expr;
        std::optional<SourceLocation> comma;
        std::function<void(const SyntaxNode&)> scan = [&](const SyntaxNode& node) {
            if (node.kind == SyntaxKind::ParenthesizedEventExpression) {
                scan(*node.as<ParenthesizedEventExpressionSyntax>().expr);
                return;
            }
            if (node.kind != SyntaxKind::BinaryEventExpression)
                return;
            const auto& binary = node.as<BinaryEventExpressionSyntax>();
            if (binary.operatorToken.kind == TokenKind::Comma && !comma)
                comma = binary.operatorToken.location();
            scan(*binary.left);
            scan(*binary.right);
        };
        if (expr)
            scan(*expr);
        if (comma)
            reporter_.report("eventlist-comma-always-ff", scope_, "always_ff", *comma,
                             "always_ff event list is separated by ','; use 'or' between the clock and "
                             "asynchronous reset events");
    }

    void checkSubroutine(const SubroutineSymbol& sub) {
        if (!isSubroutineSyntax(sub.getSyntax()) || sub.flags.has(MethodFlags::DPIImport))
            return;
        bool inClass = false;
        for (const Scope* scope = sub.getParentScope(); scope; scope = scope->asSymbol().getParentScope()) {
            const auto kind = scope->asSymbol().kind;
            if (kind == SymbolKind::ClassType || kind == SymbolKind::GenericClassDef)
                inClass = true;
        }
        const std::string name(sub.name);
        const bool isTask = sub.subroutineKind == SubroutineKind::Task;
        if (!inClass && !name.empty() && compilation_.getSystemSubroutine("$" + name))
            reporter_.report("system-function-name", scope_, name, sub.location,
                             fmt::format("user {} '{}' has the name of system {} '${}'; a missing or extra '$' "
                                         "silently calls the other one",
                                         isTask ? "task" : "function", name, isTask ? "task" : "function", name));
        if (!isImplicitlyStatic(sub))
            return;
        const auto* local = firstLocalVariable(sub, sub);
        if (!local && (!isTask || sub.getArguments().empty()))
            return; // no locals (and, for a task, no arguments): no shared storage
        reporter_.report(
            "implicit-static-subroutine", scope_, name, sub.location,
            local ? fmt::format("{} '{}' has implicit static lifetime, so local '{}' is shared by every call "
                                "(stale values, wrong results under concurrent or recursive calls); declare it "
                                "'{} automatic'",
                                isTask ? "task" : "function", name, std::string(local->name),
                                isTask ? "task" : "function")
                  : fmt::format("task '{}' has implicit static lifetime, so its arguments are storage shared by "
                                "every caller; declare it 'task automatic'",
                                name));
    }

    void checkParameter(const Symbol& param, bool isPort, bool isLocal) {
        const auto* syntax = param.getSyntax();
        if (!syntax)
            return;
        const bool portList = inParameterPortList(*syntax);
        const std::string name(param.name);
        if (portList && isPort) {
            bool noDefault = false;
            if (syntax->kind == SyntaxKind::Declarator)
                noDefault = syntax->as<DeclaratorSyntax>().initializer == nullptr;
            else if (syntax->kind == SyntaxKind::TypeAssignment)
                noDefault = syntax->as<TypeAssignmentSyntax>().assignment == nullptr;
            if (noDefault)
                reporter_.report("parameter-no-default", scope_, name, param.location,
                                 fmt::format("parameter '{}' has no default value; every instantiation must "
                                             "override it, and widths derived from it are undefined otherwise",
                                             name));
            return;
        }
        if (portList)
            return;
        const auto* decl = parameterDeclaration(param);
        if (!decl || decl->keyword.kind != TokenKind::ParameterKeyword)
            return;
        const auto* parentScope = param.getParentScope();
        if (!parentScope)
            return;
        const auto scopeKind = parentScope->asSymbol().kind;
        if (scopeKind == SymbolKind::Package) {
            // svlint parameter_in_package: a package parameter can never be
            // overridden, so the keyword misstates intent. Reported once per
            // package (generated register packages declare hundreds).
            packageParams_.push_back(&param);
            return;
        }
        if (scopeKind == SymbolKind::InstanceBody && !isLocal)
            reporter_.report("body-parameter", scope_, name, param.location,
                             fmt::format("'parameter {}' in the module body is overridable from outside the "
                                         "module; declare internal constants as localparam",
                                         name));
        else if (scopeKind == SymbolKind::InstanceBody || scopeKind == SymbolKind::GenerateBlock)
            reporter_.report("body-parameter", scope_, name, param.location,
                             fmt::format("'parameter {}' {} is silently a localparam, so an override is ignored; "
                                         "declare it localparam (or move it to the parameter port list)",
                                         name,
                                         scopeKind == SymbolKind::GenerateBlock ? "inside a generate block"
                                                                                : "in a module body with a "
                                                                                  "parameter port list"));
    }

    // Modports (nullptr = none) that child instances of `scope` request on
    // their connections to `target`.
    static void childModports(const Scope& scope, const Symbol& target, std::set<const ModportSymbol*>& out) {
        for (const auto& member : scope.members()) {
            if (member.kind == SymbolKind::Instance) {
                for (const auto& childMember : member.as<InstanceSymbol>().body.members()) {
                    if (childMember.kind != SymbolKind::InterfacePort)
                        continue;
                    const auto [conn, modport] = childMember.as<InterfacePortSymbol>().getConnection();
                    if (conn == &target)
                        out.insert(modport);
                }
            } else if (member.kind == SymbolKind::GenerateBlock) {
                if (!member.as<GenerateBlockSymbol>().isUninstantiated)
                    childModports(member.as<GenerateBlockSymbol>(), target, out);
            } else if (member.kind == SymbolKind::GenerateBlockArray) {
                for (const auto* entry : member.as<GenerateBlockArraySymbol>().entries)
                    childModports(*entry, target, out);
            }
        }
    }

    void checkInterfacePort(const InterfacePortSymbol& port) {
        if (port.isGeneric || !port.interfaceDef || !port.modport.empty())
            return;
        const auto [connected, modport] = port.getConnection();
        if (modport || !connected || connected->kind != SymbolKind::Instance)
            return;
        bool hasModports = false;
        for (const auto& member : connected->as<InstanceSymbol>().body.members())
            hasModports |= member.kind == SymbolKind::Modport;
        if (!hasModports)
            return;
        // A pass-through port feeding children that need different modports
        // cannot pick a single one.
        if (const auto* body = port.getParentScope()) {
            std::set<const ModportSymbol*> forwarded;
            childModports(*body, *connected, forwarded);
            if (forwarded.size() > 1)
                return;
        }
        const std::string name(port.name);
        reporter_.report("interface-port-no-modport", scope_, name, port.location,
                         fmt::format("interface port '{}' ({}) has no modport in its declaration or connection, so "
                                     "signal directions are not checked; use one of the interface's modports",
                                     name, std::string(port.interfaceDef->name)));
    }

    void checkAssertionActions(const Statement* pass, const Statement* fail) {
        for (const auto* action : {pass, fail}) {
            if (!action)
                continue;
            if (const auto* effect = firstSideEffect(*action)) {
                reporter_.report("assert-action-side-effect", scope_, "assert", effect->sourceRange.start(),
                                 "assertion action block modifies state; the design then behaves differently "
                                 "when assertions are disabled or not synthesized");
                return;
            }
        }
    }

    void checkQualifier(const Statement& stmt, UniquePriorityCheck check, const char* what) {
        if (check == UniquePriorityCheck::Unique0)
            reporter_.report("unique0-priority", scope_, "unique0", stmt.sourceRange.start(),
                             fmt::format("'unique0 {}' lets synthesis assume mutually exclusive items "
                                         "(parallel_case) while no-match is legal; simulation and synthesis can "
                                         "differ; prefer plain or 'unique' {}",
                                         what, what));
        else if (check == UniquePriorityCheck::Priority && !caseHasDefault(stmt, anchor_))
            reporter_.report("unique0-priority", scope_, "priority", stmt.sourceRange.start(),
                             fmt::format("'priority {}' without a default/else lets synthesis assume full "
                                         "coverage (full_case); an unmatched value holds X in synthesis but not "
                                         "in simulation",
                                         what));
    }
};

// ---- syntax / preprocessor rules -----------------------------------------------

std::string enclosingModule(const SyntaxNode& node) {
    for (const auto* parent = node.parent; parent; parent = parent->parent) {
        if (ModuleDeclarationSyntax::isKind(parent->kind))
            return std::string(parent->as<ModuleDeclarationSyntax>().header->name.valueText());
    }
    return {};
}

class SourceVisitor : public SyntaxVisitor<SourceVisitor> {
public:
    explicit SourceVisitor(Reporter& reporter) : reporter_(reporter), sm_(reporter.sm()) {}

    struct NetTypeDirective {
        SourceLocation location;
        std::string netType;
    };
    std::map<BufferID, NetTypeDirective> lastNetType;

    void visitToken(parsing::Token token) {
        for (const auto& trivia : token.trivia()) {
            if (trivia.kind != parsing::TriviaKind::Directive || !trivia.syntax())
                continue;
            const auto& directive = *trivia.syntax();
            if (directive.kind == SyntaxKind::DefaultNetTypeDirective) {
                const auto& nettype = directive.as<DefaultNetTypeDirectiveSyntax>();
                const auto location = nettype.directive.location();
                if (!sm_.isMacroLoc(location))
                    lastNetType[rootBuffer(location)] = {location, std::string(nettype.netType.rawText())};
            } else if (directive.kind == SyntaxKind::ResetAllDirective) {
                const auto location = directive.as<DirectiveSyntax>().directive.location();
                if (!sm_.isMacroLoc(location))
                    lastNetType[rootBuffer(location)] = {location, "wire"};
            }
        }
    }

    void handle(const BlockStatementSyntax& block) {
        checkMisindent(block.items);
        visitDefault(block);
    }

    void handle(const ModuleDeclarationSyntax& module) {
        auto saved = std::move(pending_);
        auto savedModule = std::move(module_);
        pending_.clear();
        module_ = std::string(module.header->name.valueText());
        visitDefault(module);
        flushPending(module_);
        pending_ = std::move(saved);
        module_ = std::move(savedModule);
    }

    void handle(const ProceduralBlockSyntax& block) {
        std::string_view kind;
        switch (block.kind) {
        case SyntaxKind::AlwaysCombBlock:
            kind = "comb";
            break;
        case SyntaxKind::AlwaysFFBlock:
            kind = "ff";
            break;
        case SyntaxKind::AlwaysLatchBlock:
            kind = "latch";
            break;
        default:
            break;
        }
        if (!kind.empty()) {
            const auto location = block.keyword.location();
            if (containsKind(*block.statement, isSequentialBlock))
                note(fmt::format("sequential-block-in-always-{}", kind), fmt::format("always_{}", kind), location,
                     fmt::format("always_{} body contains a begin/end block; svlint requires a single statement "
                                 "per always_{} (split it into one block per driven signal)",
                                 kind, kind));
            if (containsKind(*block.statement, isLoopStatement))
                note(fmt::format("loop-in-always-{}", kind), fmt::format("always_{}", kind), location,
                     fmt::format("always_{} contains a loop statement; the unrolled hardware is hidden inside "
                                 "one procedural block (use a generate loop or index the vector directly)",
                                 kind));
        }
        visitDefault(block);
    }

    void handle(const ImplicitAnsiPortSyntax& port) {
        checkPortHeader(*port.header, port.declarator->name);
        visitDefault(port);
    }

    void handle(const PortDeclarationSyntax& decl) {
        if (!decl.declarators.empty())
            checkPortHeader(*decl.header, decl.declarators[0]->name);
        visitDefault(decl);
    }

    // Report the per-module aggregates of the port-`var` rules.
    void flushPending(const std::string& module) {
        for (auto& [rule, site] : pending_) {
            std::string detail = std::move(site.detail);
            if (site.count > 1)
                detail += fmt::format(" ({} occurrences in this module; first shown)", site.count);
            reporter_.report(rule, module, site.name, site.location, std::move(detail));
        }
        pending_.clear();
    }

private:
    Reporter& reporter_;
    const SourceManager& sm_;

    struct PendingSite {
        std::string name;
        SourceLocation location;
        std::string detail;
        size_t count = 0;
    };
    std::map<std::string, PendingSite> pending_;
    std::string module_;

    void note(const std::string& rule, std::string name, SourceLocation location, std::string detail) {
        if (rule != "input-without-var" && rule != "output-without-var") {
            reporter_.report(rule, module_, name, location, std::move(detail));
            return;
        }
        auto& site = pending_[rule];
        if (site.count++ == 0) {
            site.name = std::move(name);
            site.location = location;
            site.detail = std::move(detail);
        }
    }

    static bool isSequentialBlock(SyntaxKind kind) {
        switch (kind) {
        case SyntaxKind::SequentialBlockStatement:
            return true;
        default:
            return false;
        }
    }

    static bool isLoopStatement(SyntaxKind kind) {
        switch (kind) {
        case SyntaxKind::ForLoopStatement:
        case SyntaxKind::ForeachLoopStatement:
        case SyntaxKind::LoopStatement:
        case SyntaxKind::DoWhileStatement:
        case SyntaxKind::ForeverStatement:
            return true;
        default:
            return false;
        }
    }

    static bool containsKind(const SyntaxNode& node, bool (*match)(SyntaxKind)) {
        if (match(node.kind))
            return true;
        for (size_t i = 0; i < node.getChildCount(); ++i) {
            if (const auto* child = node.childNode(i); child && containsKind(*child, match))
                return true;
        }
        return false;
    }

    // svlint input_with_var / output_with_var / inout_with_tri. Ports that
    // inherit the previous port's header have no direction token and are skipped.
    void checkPortHeader(const PortHeaderSyntax& header, parsing::Token nameToken) {
        parsing::Token direction;
        bool hasVar = false;
        bool isTri = false;
        if (header.kind == SyntaxKind::VariablePortHeader) {
            const auto& var = header.as<VariablePortHeaderSyntax>();
            direction = var.direction;
            hasVar = var.varKeyword.kind == TokenKind::VarKeyword;
        } else if (header.kind == SyntaxKind::NetPortHeader) {
            const auto& net = header.as<NetPortHeaderSyntax>();
            direction = net.direction;
            isTri = net.netType.kind == TokenKind::TriKeyword;
        } else {
            return;
        }
        const std::string name(nameToken.valueText());
        const auto location = nameToken.location();
        switch (direction.kind) {
        case TokenKind::InputKeyword:
            if (!hasVar)
                note("input-without-var", name, location,
                     fmt::format("input port '{}' is declared without 'var', so it is an implicit net whose "
                                 "extra drivers inside the module are not rejected; declare it 'input var'",
                                 name));
            break;
        case TokenKind::OutputKeyword:
            if (!hasVar)
                note("output-without-var", name, location,
                     fmt::format("output port '{}' is declared without 'var', so whether it is a net or a "
                                 "variable is implicit; declare it 'output var'",
                                 name));
            break;
        case TokenKind::InOutKeyword:
            if (!isTri)
                note("inout-without-tri", name, location,
                     fmt::format("inout port '{}' is not declared 'tri'; declare it 'inout tri' so the "
                                 "multi-driver net is explicit",
                                 name));
            break;
        default:
            break;
        }
    }

    // The top-level file a location was `include'd into, so a directive in an
    // included footer counts for the file that includes it.
    BufferID rootBuffer(SourceLocation location) const {
        auto buffer = location.buffer();
        for (auto from = sm_.getIncludedFrom(buffer); from.valid(); from = sm_.getIncludedFrom(buffer))
            buffer = from.buffer();
        return buffer;
    }

    // Leading whitespace of the token's line, or nullopt if other text
    // precedes the token on that line.
    std::optional<std::string_view> indentOf(SourceLocation location) const {
        const auto text = sm_.getSourceText(location.buffer());
        const size_t offset = location.offset();
        if (offset > text.size())
            return std::nullopt;
        const size_t lineStart = text.rfind('\n', offset == 0 ? 0 : offset - 1);
        const size_t begin = (lineStart == std::string_view::npos || offset == 0) ? 0 : lineStart + 1;
        const auto prefix = text.substr(begin, offset - begin);
        if (prefix.find_first_not_of(" \t") != std::string_view::npos)
            return std::nullopt;
        return prefix;
    }

    // Visual column (tabs to multiples of 8) of a location.
    size_t visualColumn(SourceLocation location) const {
        const auto text = sm_.getSourceText(location.buffer());
        const size_t offset = std::min<size_t>(location.offset(), text.size());
        const size_t lineStart = offset == 0 ? std::string_view::npos : text.rfind('\n', offset - 1);
        size_t col = 0;
        for (size_t i = lineStart == std::string_view::npos ? 0 : lineStart + 1; i < offset; ++i)
            col = text[i] == '\t' ? (col / 8 + 1) * 8 : col + 1;
        return col;
    }

    struct Dangling {
        const SyntaxNode* head;
        const StatementSyntax* body;
    };

    // Each single-statement body (if/else/loop without begin..end), outermost
    // first, that a following statement could have been meant to join.
    static void danglingBodies(const SyntaxNode& stmt, std::vector<Dangling>& out) {
        const StatementSyntax* body = nullptr;
        switch (stmt.kind) {
        case SyntaxKind::ConditionalStatement: {
            const auto& cond = stmt.as<ConditionalStatementSyntax>();
            if (cond.elseClause) {
                const auto& clause = *cond.elseClause->clause;
                if (!StatementSyntax::isKind(clause.kind))
                    return;
                body = &clause.as<StatementSyntax>();
            } else {
                body = cond.statement;
            }
            break;
        }
        case SyntaxKind::ForLoopStatement:
            body = stmt.as<ForLoopStatementSyntax>().statement;
            break;
        case SyntaxKind::ForeachLoopStatement:
            body = stmt.as<ForeachLoopStatementSyntax>().statement;
            break;
        case SyntaxKind::LoopStatement:
            body = stmt.as<LoopStatementSyntax>().statement;
            break;
        case SyntaxKind::ForeverStatement:
            body = stmt.as<ForeverStatementSyntax>().statement;
            break;
        default:
            return;
        }
        if (!body || body->kind == SyntaxKind::SequentialBlockStatement ||
            body->kind == SyntaxKind::ParallelBlockStatement || body->kind == SyntaxKind::EmptyStatement)
            return;
        out.push_back({&stmt, body});
        danglingBodies(*body, out);
    }

    void checkMisindent(const SyntaxList<SyntaxNode>& items) {
        std::vector<Dangling> bodies;
        for (size_t i = 0; i + 1 < items.size(); ++i) {
            const auto* next = items[i + 1];
            if (!StatementSyntax::isKind(next->kind))
                continue;
            bodies.clear();
            danglingBodies(*items[i], bodies);
            const auto nextLoc = next->getFirstToken().location();
            if (bodies.empty() || !nextLoc.valid() || sm_.isMacroLoc(nextLoc))
                continue;
            const auto nextIndent = indentOf(nextLoc);
            const auto nextLine = sm_.getLineNumber(nextLoc);
            for (const auto& [headNode, body] : bodies) {
                const auto head = headNode->getFirstToken().location();
                const auto bodyLoc = body->getFirstToken().location();
                if (!head.valid() || !bodyLoc.valid() || sm_.isMacroLoc(head) || sm_.isMacroLoc(bodyLoc) ||
                    head.buffer() != bodyLoc.buffer() || head.buffer() != nextLoc.buffer())
                    continue;
                const auto bodyLine = sm_.getLineNumber(bodyLoc);
                const auto bodyIndent = indentOf(bodyLoc);
                // Body on its own, deeper-indented line; the next statement starts
                // a later line with exactly the body's indentation (same
                // characters, so tab width cannot fake a match).
                if (bodyLine <= sm_.getLineNumber(head) ||
                    nextLine <= sm_.getLineNumber(body->getLastToken().location()) || !bodyIndent || !nextIndent ||
                    *bodyIndent != *nextIndent || visualColumn(bodyLoc) <= visualColumn(head))
                    continue;
                reporter_.report("misindent", enclosingModule(*items[i]), "begin", nextLoc,
                                 fmt::format("statement on line {} is indented as part of the body on line {}, but "
                                             "without begin/end only the first statement is controlled; it runs "
                                             "unconditionally",
                                             nextLine, bodyLine));
                break;
            }
        }
    }
};

void checkSourceRules(Compilation& compilation, Reporter& reporter) {
    const auto& sm = reporter.sm();
    SourceVisitor visitor(reporter);
    std::set<const DefineDirectiveSyntax*> macros;
    for (const auto& tree : compilation.getSyntaxTrees()) {
        tree->root().visit(visitor);
        visitor.flushPending("");
        for (const auto* define : tree->getDefinedMacros()) {
            if (!define || !macros.insert(define).second)
                continue;
            for (const auto& token : define->body) {
                if (token.kind == TokenKind::StringLiteral && token.rawText().find("``") != std::string_view::npos) {
                    const std::string name(define->name.valueText());
                    reporter.report("macro-string-paste", "", name, token.location(),
                                    fmt::format("macro '{}' uses `` inside a plain \"...\" string, where it is "
                                                "not a token paste; use `\"...`\" for a pasted string",
                                                name));
                    break;
                }
            }
        }
    }
    for (const auto& [buffer, directive] : visitor.lastNetType) {
        if (directive.netType == "wire")
            continue;
        reporter.report("default-nettype-leak", "", "`default_nettype", directive.location,
                        fmt::format("`default_nettype {} is still in effect at the end of {}; it leaks into every "
                                    "file compiled after it (restore `default_nettype wire)",
                                    directive.netType, std::string(sm.getFileName(directive.location))));
    }
}

void checkUnitScope(Compilation& compilation, Reporter& reporter) {
    for (const auto* unit : compilation.getCompilationUnits()) {
        for (const auto& member : unit->members()) {
            switch (member.kind) {
            case SymbolKind::Parameter:
            case SymbolKind::TypeParameter:
            case SymbolKind::Variable:
            case SymbolKind::Net:
            case SymbolKind::TypeAlias:
            case SymbolKind::Subroutine:
                break;
            default:
                continue;
            }
            if (!member.location.valid() || !member.getSyntax())
                continue;
            const std::string name(member.name);
            reporter.report("unit-scope-declaration", "$unit", name, member.location,
                            fmt::format("'{}' is declared in the $unit compilation-unit scope; its visibility "
                                        "depends on file order and compilation-unit mode; move it into a package",
                                        name));
        }
    }
}

} // namespace

std::vector<Issue> collectStyleLintIssues(slang::ast::Compilation& compilation, const std::string& top) {
    Reporter reporter(*compilation.getSourceManager());
    DesignVisitor design(compilation, reporter);
    for (const auto* instance : compilation.getRoot().topInstances) {
        if (instance && (top.empty() || instance->name == top))
            instance->visit(design);
    }
    for (const auto* package : compilation.getPackages()) {
        if (!package || package->name == "std" || !package->getSyntax())
            continue;
        design.setScope(std::string(package->name));
        package->visit(design);
        design.flushPackageParameters();
    }
    for (const auto* unit : compilation.getCompilationUnits()) {
        design.setScope("$unit");
        for (const auto& member : unit->members()) {
            if (member.kind == SymbolKind::Subroutine)
                member.visit(design);
        }
    }
    checkUnitScope(compilation, reporter);
    checkSourceRules(compilation, reporter);
    return reporter.take();
}

} // namespace connect
