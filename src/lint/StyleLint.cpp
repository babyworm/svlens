#include "lint/LintRules.h"

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/Compilation.h>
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

#include <map>
#include <set>
#include <string>
#include <utility>

// Style rules (svlint / Verible / Verilator / Icarus) that point at real
// defect risk rather than pure formatting:
//   legacy-always            plain `always` where always_comb/always_ff fits
//   implicit-static-subroutine  module/package function or task with implicit
//                            static lifetime and shared storage
//   body-parameter           `parameter` outside a parameter port list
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
        if (member.kind == SymbolKind::Variable && &member != sub.returnValVar)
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
    case TimingControlKind::SignalEvent:
        (timing.as<SignalEventControl>().edge == EdgeKind::None ? anyLevel : anyEdge) = true;
        return true;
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

bool caseHasDefault(const Statement& stmt) {
    if (stmt.kind == StatementKind::Case)
        return stmt.as<CaseStatement>().defaultCase != nullptr;
    if (stmt.kind == StatementKind::PatternCase)
        return stmt.as<PatternCaseStatement>().defaultCase != nullptr;
    if (stmt.kind == StatementKind::Conditional)
        return stmt.as<ConditionalStatement>().ifFalse != nullptr;
    return true;
}

// ---- elaborated-design rules --------------------------------------------------

class DesignVisitor : public ASTVisitor<DesignVisitor, true, false> {
public:
    DesignVisitor(Compilation& compilation, Reporter& reporter) : compilation_(compilation), reporter_(reporter) {}

    void setScope(std::string scope) { scope_ = std::move(scope); }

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
        visitDefault(block);
    }

    void handle(const SubroutineSymbol& sub) {
        checkSubroutine(sub);
        visitDefault(sub);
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
        checkAssertionActions(stmt.ifTrue, stmt.ifFalse, stmt.sourceRange.start());
        visitDefault(stmt);
    }

    void handle(const ConcurrentAssertionStatement& stmt) {
        checkAssertionActions(stmt.ifTrue, stmt.ifFalse, stmt.sourceRange.start());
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
        if (!isTask && !local)
            return; // a pure static function without locals cannot leak state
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
        const std::string name(port.name);
        reporter_.report("interface-port-no-modport", scope_, name, port.location,
                         fmt::format("interface port '{}' ({}) has no modport in its declaration or connection, so "
                                     "signal directions are not checked; use one of the interface's modports",
                                     name, std::string(port.interfaceDef->name)));
    }

    void checkAssertionActions(const Statement* pass, const Statement* fail, SourceLocation location) {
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
        (void)location;
    }

    void checkQualifier(const Statement& stmt, UniquePriorityCheck check, const char* what) {
        if (check == UniquePriorityCheck::Unique0)
            reporter_.report("unique0-priority", scope_, "unique0", stmt.sourceRange.start(),
                             fmt::format("'unique0 {}' lets synthesis assume mutually exclusive items "
                                         "(parallel_case) while no-match is legal; simulation and synthesis can "
                                         "differ; prefer plain or 'unique' {}",
                                         what, what));
        else if (check == UniquePriorityCheck::Priority && !caseHasDefault(stmt))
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
                    lastNetType[location.buffer()] = {location, std::string(nettype.netType.rawText())};
            } else if (directive.kind == SyntaxKind::ResetAllDirective) {
                const auto location = directive.as<DirectiveSyntax>().directive.location();
                if (!sm_.isMacroLoc(location))
                    lastNetType[location.buffer()] = {location, "wire"};
            }
        }
    }

    void handle(const BlockStatementSyntax& block) {
        checkMisindent(block.items);
        visitDefault(block);
    }

private:
    Reporter& reporter_;
    const SourceManager& sm_;

    // The innermost single-statement body that a following statement could
    // have been meant to join (if/else/loop without begin..end).
    static const StatementSyntax* danglingBody(const SyntaxNode& stmt) {
        const StatementSyntax* body = nullptr;
        switch (stmt.kind) {
        case SyntaxKind::ConditionalStatement: {
            const auto& cond = stmt.as<ConditionalStatementSyntax>();
            if (cond.elseClause) {
                const auto& clause = *cond.elseClause->clause;
                if (!StatementSyntax::isKind(clause.kind))
                    return nullptr;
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
            return nullptr;
        }
        if (!body || body->kind == SyntaxKind::SequentialBlockStatement ||
            body->kind == SyntaxKind::ParallelBlockStatement || body->kind == SyntaxKind::EmptyStatement)
            return nullptr;
        if (const auto* inner = danglingBody(*body))
            return inner;
        return body;
    }

    void checkMisindent(const SyntaxList<SyntaxNode>& items) {
        for (size_t i = 0; i + 1 < items.size(); ++i) {
            const auto* stmt = items[i];
            const auto* next = items[i + 1];
            const auto* body = danglingBody(*stmt);
            if (!body || !StatementSyntax::isKind(next->kind))
                continue;
            const auto head = stmt->getFirstToken().location();
            const auto bodyLoc = body->getFirstToken().location();
            const auto nextLoc = next->getFirstToken().location();
            if (!head.valid() || !bodyLoc.valid() || !nextLoc.valid() || sm_.isMacroLoc(head) ||
                sm_.isMacroLoc(bodyLoc) || sm_.isMacroLoc(nextLoc) || head.buffer() != bodyLoc.buffer() ||
                head.buffer() != nextLoc.buffer())
                continue;
            const auto bodyEnd = body->getLastToken().location();
            const auto headLine = sm_.getLineNumber(head);
            const auto bodyLine = sm_.getLineNumber(bodyLoc);
            const auto nextLine = sm_.getLineNumber(nextLoc);
            const auto bodyCol = sm_.getColumnNumber(bodyLoc);
            // Body on its own, deeper-indented line; the next statement starts a
            // later line at exactly the body's column.
            if (bodyLine <= headLine || nextLine <= sm_.getLineNumber(bodyEnd) ||
                bodyCol <= sm_.getColumnNumber(head) || sm_.getColumnNumber(nextLoc) != bodyCol)
                continue;
            reporter_.report("misindent", enclosingModule(*stmt), "begin", nextLoc,
                             fmt::format("statement on line {} is indented as part of the body on line {}, but "
                                         "without begin/end only the first statement is controlled; it runs "
                                         "unconditionally",
                                         nextLine, bodyLine));
        }
    }
};

void checkSourceRules(Compilation& compilation, Reporter& reporter) {
    const auto& sm = reporter.sm();
    SourceVisitor visitor(reporter);
    std::set<const DefineDirectiveSyntax*> macros;
    for (const auto& tree : compilation.getSyntaxTrees()) {
        tree->root().visit(visitor);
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
