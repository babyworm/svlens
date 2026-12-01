#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/ast/symbols/AttributeSymbol.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/Expression.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/Statement.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/SemanticFacts.h"

#include <cstring>

namespace sv_cdccheck {

FFClassifier::FFClassifier(slang::ast::Compilation& compilation,
                           ClockDatabase& clock_db)
    : compilation_(compilation), clock_db_(clock_db) {}

// Information extracted from one SignalEventControl
struct EventInfo {
    std::string signal_name;
    std::string signal_path;
    const slang::ast::ValueSymbol* symbol = nullptr;
    bool is_posedge = false;
    bool is_negedge = false;
    bool is_scalar = false;
};

static std::string eventSignalPath(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::NamedValue)
        return expr.as<slang::ast::NamedValueExpression>().symbol.getHierarchicalPath();
    if (expr.kind == EK::HierarchicalValue)
        return expr.as<slang::ast::HierarchicalValueExpression>().symbol.getHierarchicalPath();
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        const auto base = eventSignalPath(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == EK::Conversion)
        return eventSignalPath(expr.as<slang::ast::ConversionExpression>().operand());
    return {};
}

// Parse a single SignalEventControl into EventInfo
static EventInfo parseSignalEvent(const slang::ast::SignalEventControl& sec) {
    EventInfo info;
    const auto& expr = sec.expr.unwrapImplicitConversions();
    if (expr.kind == slang::ast::ExpressionKind::NamedValue ||
        expr.kind == slang::ast::ExpressionKind::HierarchicalValue) {
        const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
        info.signal_name = symbol.name;
        info.signal_path = symbol.getHierarchicalPath();
        info.symbol = &symbol;
        info.is_scalar = expr.type->isIntegral() && expr.type->getBitWidth() == 1;
    }
    info.is_posedge = (sec.edge == slang::ast::EdgeKind::PosEdge);
    info.is_negedge = (sec.edge == slang::ast::EdgeKind::NegEdge);
    return info;
}

// Extract all signal events from a TimingControl (handles both single event and event list)
static std::vector<EventInfo> extractEvents(const slang::ast::TimingControl& timing) {
    std::vector<EventInfo> events;

    if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
        events.push_back(parseSignalEvent(timing.as<slang::ast::SignalEventControl>()));
    }
    else if (timing.kind == slang::ast::TimingControlKind::EventList) {
        auto& list = timing.as<slang::ast::EventListControl>();
        for (auto* ev : list.events) {
            if (ev && ev->kind == slang::ast::TimingControlKind::SignalEvent) {
                events.push_back(parseSignalEvent(ev->as<slang::ast::SignalEventControl>()));
            }
        }
    }
    return events;
}

// Classify events into clock and reset(s)
struct SensitivityInfo {
    std::string clock_name;
    std::string clock_path;
    Edge clock_edge = Edge::Posedge;
    std::string reset_name;
    std::string reset_path;
    bool reset_is_async = false;
    ResetSignal::Polarity reset_polarity = ResetSignal::Polarity::ActiveLow;
};

static SensitivityInfo classifyEvents(const std::vector<EventInfo>& events,
                                      bool* multi_clock_error = nullptr) {
    SensitivityInfo info;

    // Count clock-like signals in sensitivity list
    int clock_count = 0;
    for (auto& ev : events) {
        if (ClockTreeAnalyzer::isClockName(ev.signal_name) &&
            !ClockTreeAnalyzer::isResetName(ev.signal_name))
            clock_count++;
    }
    if (multi_clock_error)
        *multi_clock_error = (clock_count >= 2);

    // Heuristic: in always_ff @(posedge clk or negedge rst_n),
    // the clock is the posedge signal with a clock-like name,
    // the reset is the other signal.
    for (auto& ev : events) {
        bool looks_like_clock = ClockTreeAnalyzer::isClockName(ev.signal_name);
        bool looks_like_reset = ClockTreeAnalyzer::isResetName(ev.signal_name);

        if (looks_like_clock && !looks_like_reset) {
            if (info.clock_name.empty()) {
                info.clock_name = ev.signal_name;
                info.clock_path = ev.signal_path;
                info.clock_edge = ev.is_posedge ? Edge::Posedge : Edge::Negedge;
            }
        }
        else if (looks_like_reset && !looks_like_clock) {
            info.reset_name = ev.signal_name;
            info.reset_path = ev.signal_path;
            info.reset_is_async = true; // in sensitivity list = async reset
            info.reset_polarity = ev.is_negedge ?
                ResetSignal::Polarity::ActiveLow : ResetSignal::Polarity::ActiveHigh;
        }
    }

    // Fallback: if no clock found by name, use the first posedge signal
    if (info.clock_name.empty()) {
        for (auto& ev : events) {
            if (ev.is_posedge && !ClockTreeAnalyzer::isResetName(ev.signal_name)) {
                info.clock_name = ev.signal_name;
                info.clock_path = ev.signal_path;
                info.clock_edge = Edge::Posedge;
                break;
            }
        }
    }

    // Fallback: if still no clock, use first event
    if (info.clock_name.empty() && !events.empty()) {
        info.clock_name = events[0].signal_name;
        info.clock_path = events[0].signal_path;
        info.clock_edge = events[0].is_posedge ? Edge::Posedge : Edge::Negedge;
    }

    return info;
}

using FloatingClockCandidates = std::unordered_map<const slang::ast::ValueSymbol*, std::vector<FFNode*>>;

static bool isOpenClockPort(const slang::ast::ValueSymbol& signal) {
    using namespace slang::ast;
    const auto* body = signal.getParentScope()->asSymbol().as_if<InstanceBodySymbol>();
    const auto* inst = body ? body->parentInstance : nullptr;
    if (!inst || inst->isTopLevel() || !inst->isModule() || signal.getInitializer() || !signal.getType().isFourState())
        return false;
    const auto* net = signal.as_if<NetSymbol>();
    if (net ? net->netType.netKind != NetType::Wire : signal.kind != SymbolKind::Variable)
        return false;

    const auto* ref = signal.getFirstPortBackref();
    if (!ref || ref->getNextBackreference())
        return false;
    const auto& port = *ref->port;
    if (port.direction != ArgumentDirection::In || port.isNullPort || port.internalSymbol != &signal ||
        port.name != signal.name || port.hasInitializer())
        return false;

    const auto* parent = inst->getParentScope()->getContainingInstance();
    if (inst->getDefinition().unconnectedDrive != UnconnectedDrive::None ||
        (parent && parent->getDefinition().unconnectedDrive != UnconnectedDrive::None))
        return false;
    const auto* connection = inst->getPortConnection(port);
    return connection && !connection->getExpression();
}

static void confirmFloatingClocks(const slang::ast::RootSymbol& root, FloatingClockCandidates& candidates) {
    using namespace slang::ast;
    if (candidates.empty())
        return;

    // Prove isolation by symbol identity. Anything beyond a direct event
    // read may carry a driver, including a collapsed child port, a switch,
    // a net alias or a force from another instance.
    auto check = makeVisitor([&](auto&, const NamedValueExpression& expr) { candidates.erase(&expr.symbol); },
                             [&](auto&, const HierarchicalValueExpression& expr) { candidates.erase(&expr.symbol); },
                             [&](auto& self, const SignalEventControl& event) {
                                 if (!event.expr.unwrapImplicitConversions().template as_if<ValueExpressionBase>())
                                     event.expr.visit(self);
                                 if (event.iffCondition)
                                     event.iffCondition->visit(self);
                             },
                             [&](auto& self, const InstanceSymbol& inst) {
                                 for (const auto* connection : inst.getPortConnections())
                                     if (connection)
                                         if (const auto* expr = connection->getExpression())
                                             expr->visit(self);
                                 self.visitDefault(inst);
                             },
                             [&](auto& self, const UninstantiatedDefSymbol& inst) {
                                 for (const auto* expr : inst.getPortConnections())
                                     expr->visit(self);
                             },
                             [&](auto& self, const PortSymbol& port) {
                                 if (!port.internalSymbol && !port.isNullPort)
                                     if (const auto* expr = port.getInternalExpr())
                                         expr->visit(self);
                                 self.visitDefault(port);
                             },
                             [&](auto& self, const MultiPortSymbol& port) {
                                 for (const auto* part : port.ports)
                                     part->visit(self);
                             },
                             [&](auto& self, const GenerateBlockSymbol& block) {
                                 if (!block.isUninstantiated)
                                     self.visitDefault(block);
                             });
    root.visit(check);
    for (const auto& [signal, flops] : candidates)
        for (auto* ff : flops)
            ff->floating_clock = true;
}

// Per-variable assignment info for FF classification (LHS variable + RHS fanin)
struct FFAssignInfo {
    std::string lhs_name;
    const slang::ast::Expression* rhs;
    std::vector<const slang::ast::Expression*> guards;
    // Conjunction of the branch conditions on this assignment's path.
    GuardExpr path_guard;
    std::string declared_path;
    int lhs_width = 0;
    bool whole_register = false;
};

// Setup needs the declaring symbol at each read, including reads inside
// functions. Keep the existing signal names for synchronizer classification.
static void collectSetupInputPorts(const FFAssignInfo& assignment, const ClockDatabase& db,
                                   std::vector<std::string>& ports) {
    auto addPorts = [&](const slang::ast::Symbol& symbol) {
        auto it = db.top_input_reach.find(symbol.getHierarchicalPath());
        if (it == db.top_input_reach.end())
            return;
        for (const auto& port : it->second) {
            if (std::find(ports.begin(), ports.end(), port) == ports.end())
                ports.push_back(port);
        }
    };
    visitSetupReads(*assignment.rhs, addPorts);
    for (const auto* guard : assignment.guards)
        visitSetupReads(*guard, addPorts);
}

static bool hasSequentialEdgeEvent(const std::vector<EventInfo>& events) {
    return std::any_of(events.begin(), events.end(), [](const EventInfo& ev) {
        return ev.is_posedge || ev.is_negedge;
    });
}

static std::optional<bool> constantGuard(const GuardExpr& guard) {
    using Op = GuardExpr::Op;
    if (guard.op == Op::Zero || guard.op == Op::One)
        return guard.op == Op::One;
    if (guard.op == Op::Not) {
        auto operand = constantGuard(guard.args.front());
        return operand ? std::optional(!*operand) : std::nullopt;
    }
    if (guard.op == Op::And || guard.op == Op::Or) {
        const bool controlling = guard.op == Op::Or;
        bool allKnown = true;
        for (const auto& operand : guard.args) {
            const auto value = constantGuard(operand);
            if (value == controlling)
                return controlling;
            allKnown &= value.has_value();
        }
        if (allKnown)
            return !controlling;
    }
    return std::nullopt;
}

// Evaluate writes to a one-bit register assuming its current value is high.
// Only a definite zero on every path can override the pulse rule's hold filter.
enum class HighBitUpdate { NoWrite, Clear, Unknown };

static HighBitUpdate updateWhenHigh(const slang::ast::Statement& stmt, const slang::ast::Symbol& reg) {
    using namespace slang::ast;
    if (const auto* block = stmt.as_if<BlockStatement>())
        return block->blockKind == StatementBlockKind::Sequential ? updateWhenHigh(block->body, reg)
                                                                  : HighBitUpdate::Unknown;
    if (const auto* list = stmt.as_if<StatementList>()) {
        auto result = HighBitUpdate::NoWrite;
        for (const auto* child : list->list) {
            const auto update = updateWhenHigh(*child, reg);
            if (update == HighBitUpdate::NoWrite)
                continue;
            // Multiple writes may override a clear.
            if (result != HighBitUpdate::NoWrite)
                return HighBitUpdate::Unknown;
            result = update;
        }
        return result;
    }
    if (const auto* cond = stmt.as_if<ConditionalStatement>()) {
        const auto taken = updateWhenHigh(cond->ifTrue, reg);
        if (cond->conditions.size() == 1 && !cond->conditions[0].pattern) {
            const auto* select = cond->conditions[0].expr->as_if<NamedValueExpression>();
            if (select && &select->symbol == &reg)
                return taken;
        }
        const auto other = cond->ifFalse ? updateWhenHigh(*cond->ifFalse, reg) : HighBitUpdate::NoWrite;
        return taken == other ? taken : HighBitUpdate::Unknown;
    }
    const auto* expr = stmt.as_if<ExpressionStatement>();
    const auto* assign = expr ? expr->expr.as_if<AssignmentExpression>() : nullptr;
    if (!assign || !assign->isNonBlocking() || assign->timingControl)
        return HighBitUpdate::Unknown;
    const auto* lhs = assign->left().as_if<NamedValueExpression>();
    if (!lhs || assign->isCompound())
        return HighBitUpdate::Unknown;
    if (&lhs->symbol != &reg)
        return HighBitUpdate::NoWrite;

    const auto& rhs = assign->right().unwrapImplicitConversions();
    if (rhs.kind == ExpressionKind::IntegerLiteral || rhs.kind == ExpressionKind::UnbasedUnsizedIntegerLiteral)
        return buildGuardExpr(rhs).op == GuardExpr::Op::Zero ? HighBitUpdate::Clear : HighBitUpdate::Unknown;

    const auto* binary = rhs.as_if<BinaryExpression>();
    if (binary && (binary->op == BinaryOperator::BinaryAnd || binary->op == BinaryOperator::LogicalAnd)) {
        const auto invertedSelf = [&](const Expression& operand) {
            const auto* unary = operand.as_if<UnaryExpression>();
            if (!unary || (unary->op != UnaryOperator::BitwiseNot && unary->op != UnaryOperator::LogicalNot))
                return false;
            const auto* value = unary->operand().as_if<NamedValueExpression>();
            return value && &value->symbol == &reg;
        };
        if (invertedSelf(binary->left()) || invertedSelf(binary->right()))
            return HighBitUpdate::Clear;
    }
    return HighBitUpdate::Unknown;
}

static const slang::ast::Statement& unwrapSingleStatement(const slang::ast::Statement& stmt) {
    using namespace slang::ast;
    if (const auto* block = stmt.as_if<BlockStatement>(); block && block->blockKind == StatementBlockKind::Sequential)
        return unwrapSingleStatement(block->body);
    if (const auto* list = stmt.as_if<StatementList>(); list && list->list.size() == 1)
        return unwrapSingleStatement(*list->list.front());
    return stmt;
}

static const slang::ast::Expression* wholeRegisterUpdate(const slang::ast::Statement& stmt,
                                                         const slang::ast::Symbol& reg) {
    using namespace slang::ast;
    const auto* expr = unwrapSingleStatement(stmt).as_if<ExpressionStatement>();
    const auto* assign = expr ? expr->expr.as_if<AssignmentExpression>() : nullptr;
    if (!assign || !assign->isNonBlocking() || assign->isCompound() || assign->timingControl)
        return nullptr;
    const auto* lhs = assign->left().as_if<NamedValueExpression>();
    return lhs && &lhs->symbol == &reg ? &assign->right() : nullptr;
}

struct ResetBranches {
    const slang::ast::Statement* asserted = nullptr;
    const slang::ast::Statement* released = nullptr;
};

static ResetBranches resetBranches(const slang::ast::Statement& stmt, const EventInfo& event) {
    using namespace slang::ast;
    const auto* cond = unwrapSingleStatement(stmt).as_if<ConditionalStatement>();
    if (!cond || cond->conditions.size() != 1 || cond->conditions.front().pattern || event.signal_path.empty())
        return {};
    const auto* test = &cond->conditions.front().expr->unwrapImplicitConversions();
    const auto* inverted = test->as_if<UnaryExpression>();
    if (inverted &&
        (inverted->op == UnaryOperator::LogicalNot || (event.is_scalar && inverted->op == UnaryOperator::BitwiseNot))) {
        test = &inverted->operand();
    } else {
        inverted = nullptr;
    }
    if (eventSignalPath(*test) != event.signal_path)
        return {};
    return (inverted != nullptr) == event.is_negedge ? ResetBranches{&cond->ifTrue, cond->ifFalse}
                                                     : ResetBranches{cond->ifFalse, &cond->ifTrue};
}

static std::optional<FreeRunningUpdate> freeRunningUpdate(const slang::ast::Statement& stmt,
                                                          const slang::ast::VariableSymbol& reg,
                                                          const SensitivityInfo& sensitivity,
                                                          const std::vector<EventInfo>& events,
                                                          const slang::ast::Symbol& owner) {
    using namespace slang::ast;
    const auto* body = &unwrapSingleStatement(stmt);
    EvalContext context(owner);
    if (sensitivity.reset_is_async && events.size() == 2 && !sensitivity.reset_path.empty()) {
        const auto event = std::find_if(events.begin(), events.end(), [&](const EventInfo& ev) {
            return ev.signal_path == sensitivity.reset_path && (ev.is_negedge || ev.is_posedge);
        });
        const auto branches = event != events.end() ? resetBranches(stmt, *event) : ResetBranches{};
        if (!branches.asserted || !branches.released)
            return std::nullopt;
        const auto* resetValue = wholeRegisterUpdate(*branches.asserted, reg);
        if (!resetValue)
            return std::nullopt;
        const auto value = resetValue->eval(context);
        if (!value.isInteger() || value.hasUnknown())
            return std::nullopt;
        body = branches.released;
    } else if (events.size() != 1 || !sensitivity.reset_name.empty()) {
        return std::nullopt;
    } else if (reg.getType().isFourState()) {
        const auto* init = reg.getInitializer();
        const auto value = init ? init->eval(context) : slang::ConstantValue{};
        if (!value.isInteger() || value.hasUnknown())
            return std::nullopt;
    }

    const auto* next = wholeRegisterUpdate(*body, reg);
    if (!next)
        return std::nullopt;
    auto isRegister = [&](const Expression& operand) {
        const auto* rhs = operand.unwrapImplicitConversions().as_if<NamedValueExpression>();
        return rhs && &rhs->symbol == &reg;
    };
    const auto& rhs = next->unwrapImplicitConversions();
    if (const auto* invert = rhs.as_if<UnaryExpression>()) {
        if (invert->op == UnaryOperator::BitwiseNot && isRegister(invert->operand()))
            return FreeRunningUpdate{0, true};
        return std::nullopt;
    }
    const auto* step = rhs.as_if<BinaryExpression>();
    if (!step || (step->op != BinaryOperator::Add && step->op != BinaryOperator::Subtract))
        return std::nullopt;
    const Expression* delta = nullptr;
    if (isRegister(step->left()))
        delta = &step->right();
    else if (step->op == BinaryOperator::Add && isRegister(step->right()))
        delta = &step->left();
    if (!delta)
        return std::nullopt;
    const auto value = delta->eval(context);
    if (!value.isInteger() || value.hasUnknown())
        return std::nullopt;
    const auto stepBits = value.integer().resize(reg.getType().getBitWidth());
    for (unsigned bit = 0; bit < stepBits.getBitWidth(); ++bit) {
        if (stepBits[bit] == slang::logic_t(1))
            return FreeRunningUpdate{bit, false};
    }
    return std::nullopt;
}

// Collect variable names assigned in a statement (the FF registers) with fanin info
static void collectAssignedVars(const slang::ast::Statement& stmt, std::vector<std::string>& vars,
                                std::vector<FFAssignInfo>& assign_infos,
                                const std::vector<const slang::ast::Expression*>& guards,
                                const std::vector<GuardExpr>& path, const slang::ast::Symbol& owner) {
    switch (stmt.kind) {
        case slang::ast::StatementKind::ExpressionStatement: {
            auto& exprStmt = stmt.as<slang::ast::ExpressionStatement>();
            auto& expr = exprStmt.expr;
            if (expr.kind == slang::ast::ExpressionKind::Assignment) {
                // LHS shape handling (NamedValue / paired Concatenation
                // / fallback broadcast) is shared with collectAssignments
                // in ast_utils.cpp -- both consumers need positional
                // bit-aware matching for the ZipCPU 2-FF concat idiom.
                const auto& assignment = expr.as<slang::ast::AssignmentExpression>();
                const auto& lhs = assignment.left();
                const bool directMember =
                    lhs.kind == slang::ast::ExpressionKind::MemberAccess && lhs.type && lhs.type->isIntegral();
                const std::string memberPath = directMember ? eventSignalPath(lhs) : std::string{};
                const int memberWidth = directMember ? static_cast<int>(lhs.type->getBitWidth()) : 0;
                const bool whole = lhs.kind == slang::ast::ExpressionKind::NamedValue || directMember;
                forEachAssignmentRHS(assignment, [&vars, &assign_infos, &guards, &path, &memberPath, memberWidth,
                                                  whole](std::string lhs_name, const slang::ast::Expression& rhs) {
                    if (std::find(vars.begin(), vars.end(), lhs_name) == vars.end())
                        vars.push_back(lhs_name);
                    FFAssignInfo info;
                    info.lhs_name = std::move(lhs_name);
                    info.rhs = &rhs;
                    info.guards = guards;
                    info.path_guard.op = GuardExpr::Op::And;
                    info.path_guard.args = path;
                    info.declared_path = memberPath;
                    info.lhs_width = memberWidth;
                    info.whole_register = whole;
                    assign_infos.push_back(std::move(info));
                });
            }
            break;
        }
        case slang::ast::StatementKind::Timed: {
            auto& timed = stmt.as<slang::ast::TimedStatement>();
            collectAssignedVars(timed.stmt, vars, assign_infos, guards, path, owner);
            break;
        }
        case slang::ast::StatementKind::Block: {
            auto& block = stmt.as<slang::ast::BlockStatement>();
            collectAssignedVars(block.body, vars, assign_infos, guards, path, owner);
            break;
        }
        case slang::ast::StatementKind::List: {
            auto& list = stmt.as<slang::ast::StatementList>();
            for (auto* child : list.list)
                if (child)
                    collectAssignedVars(*child, vars, assign_infos, guards, path, owner);
            break;
        }
        case slang::ast::StatementKind::Conditional: {
            auto& cond = stmt.as<slang::ast::ConditionalStatement>();
            auto conditionalGuards = guards;
            GuardExpr taken;
            taken.op = GuardExpr::Op::And;
            for (const auto& condition : cond.conditions) {
                conditionalGuards.push_back(condition.expr);
                taken.args.push_back(buildGuardExpr(*condition.expr));
            }
            auto truePath = path;
            truePath.push_back(taken);
            collectAssignedVars(cond.ifTrue, vars, assign_infos, conditionalGuards, truePath, owner);
            if (cond.ifFalse) {
                auto falsePath = path;
                GuardExpr notTaken;
                notTaken.op = GuardExpr::Op::Not;
                notTaken.args.push_back(std::move(taken));
                falsePath.push_back(std::move(notTaken));
                collectAssignedVars(*cond.ifFalse, vars, assign_infos, conditionalGuards, falsePath, owner);
            }
            break;
        }
        case slang::ast::StatementKind::Case: {
            const auto& cs = stmt.as<slang::ast::CaseStatement>();
            if (const auto selected = knownCaseBranch(cs, owner)) {
                if (*selected)
                    collectAssignedVars(**selected, vars, assign_infos, guards, path, owner);
                break;
            }
            auto caseGuards = guards;
            caseGuards.push_back(&cs.expr);
            GuardExpr anyMatch;
            anyMatch.op = GuardExpr::Op::Or;
            bool allMatchesKnown = true;
            for (const auto& item : cs.items) {
                GuardExpr match;
                match.op = GuardExpr::Op::Or;
                bool booleanMatch = cs.condition == slang::ast::CaseStatementCondition::Normal && cs.expr.type &&
                                    cs.expr.type->getBitWidth() == 1;
                auto itemGuards = caseGuards;
                for (const auto* expression : item.expressions) {
                    itemGuards.push_back(expression);
                    const auto* value = expression->getConstant();
                    const auto bit =
                        value && *value && value->isInteger() ? value->integer().as<uint64_t>() : std::nullopt;
                    if (!bit || *bit > 1) {
                        booleanMatch = false;
                        continue;
                    }
                    auto condition = buildGuardExpr(cs.expr);
                    if (*bit == 0) {
                        GuardExpr negated;
                        negated.op = GuardExpr::Op::Not;
                        negated.args.push_back(std::move(condition));
                        condition = std::move(negated);
                    }
                    match.args.push_back(std::move(condition));
                }
                auto itemPath = path;
                if (booleanMatch && !match.args.empty()) {
                    itemPath.push_back(match);
                    anyMatch.args.push_back(std::move(match));
                } else {
                    // An unmodeled choice only narrows an outer capture
                    // condition. Overapproximate its load, never invent a
                    // synchronized qualifier from that choice.
                    allMatchesKnown = false;
                }
                collectAssignedVars(*item.stmt, vars, assign_infos, itemGuards, itemPath, owner);
            }
            if (cs.defaultCase) {
                auto defaultPath = path;
                if (allMatchesKnown) {
                    GuardExpr notMatched;
                    notMatched.op = GuardExpr::Op::Not;
                    notMatched.args.push_back(std::move(anyMatch));
                    defaultPath.push_back(std::move(notMatched));
                }
                collectAssignedVars(*cs.defaultCase, vars, assign_infos, caseGuards, defaultPath, owner);
            }
            break;
        }
        case slang::ast::StatementKind::PatternCase: {
            const auto& cs = stmt.as<slang::ast::PatternCaseStatement>();
            auto caseGuards = guards;
            caseGuards.push_back(&cs.expr);
            for (const auto& item : cs.items) {
                auto itemGuards = caseGuards;
                if (item.filter)
                    itemGuards.push_back(item.filter);
                collectAssignedVars(*item.stmt, vars, assign_infos, itemGuards, path, owner);
            }
            if (cs.defaultCase)
                collectAssignedVars(*cs.defaultCase, vars, assign_infos, caseGuards, path, owner);
            break;
        }
        default: break;
    }
}

// Forward declarations
static void processInstance(const slang::ast::InstanceSymbol& inst, const std::string& prefix,
                            const std::string& primitive_name, ClockDatabase& clock_db,
                            std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                            std::vector<FFClassificationError>& errors, FloatingClockCandidates& floating_clocks);

static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, ClockDatabase& clock_db,
                           std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                           std::vector<FFClassificationError>& errors, FloatingClockCandidates& floating_clocks);

// Walk an instance and extract FFs from always_ff blocks
static void processInstance(const slang::ast::InstanceSymbol& inst, const std::string& prefix,
                            const std::string& primitive_name, ClockDatabase& clock_db,
                            std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                            std::vector<FFClassificationError>& errors, FloatingClockCandidates& floating_clocks) {
    std::string inst_path = prefix.empty() ?
        std::string(inst.name) : prefix + "." + std::string(inst.name);

    processMembers(inst.body, inst_path, inst_path, primitive_name, clock_db, ff_nodes, latch_warnings, errors,
                   floating_clocks);
}

// Walk members of any scope (InstanceBody, GenerateBlock, etc.)
static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, ClockDatabase& clock_db,
                           std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                           std::vector<FFClassificationError>& errors, FloatingClockCandidates& floating_clocks) {
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = member.as<slang::ast::ProceduralBlockSymbol>();

            // Flag latches as warnings (spec 4.2.3)
            if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysLatch) {
                latch_warnings.push_back({inst_path,
                    "[Ac_conv03] always_latch detected — not a proper FF for CDC analysis"});
                continue;
            }

            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;

            auto& body = block.getBody();

            // The body of always_ff is typically a TimedStatement
            const slang::ast::TimingControl* timing = nullptr;
            const slang::ast::Statement* inner_stmt = nullptr;

            if (body.kind == slang::ast::StatementKind::Timed) {
                auto& timed = body.as<slang::ast::TimedStatement>();
                timing = &timed.timing;
                inner_stmt = &timed.stmt;
            }

            if (!timing) continue;

            // Extract clock and reset from sensitivity list
            auto events = extractEvents(*timing);
            if (block.procedureKind == slang::ast::ProceduralBlockKind::Always &&
                !hasSequentialEdgeEvent(events))
                continue;
            bool multi_clock = false;
            auto sens = classifyEvents(events, &multi_clock);

            if (multi_clock) {
                std::string clock_names;
                for (auto& ev : events) {
                    if (ClockTreeAnalyzer::isClockName(ev.signal_name) &&
                        !ClockTreeAnalyzer::isResetName(ev.signal_name)) {
                        if (!clock_names.empty()) clock_names += ", ";
                        clock_names += ev.signal_name;
                    }
                }
                errors.push_back({inst_path,
                    "[Ac_cdc11] Multiple clock edges in sensitivity list: " + clock_names +
                    ". FF may have ambiguous clocking."});
            }

            if (sens.clock_name.empty()) continue;

            // Find or create the domain for this clock
            ClockDomain* domain = nullptr;

            // The bound event symbol identifies the clock even when the FF
            // reads it from another generate scope with same-named siblings.
            // An explicitly generated clock at that path overrides its master.
            for (auto& src : clock_db.sources) {
                if (src->type == ClockSource::Type::Generated && src->origin_signal == sens.clock_path) {
                    domain = clock_db.findOrCreateDomain(src.get(), sens.clock_edge);
                    break;
                }
            }
            if (!domain) {
                auto net = clock_db.net_by_path.find(sens.clock_path);
                if (net != clock_db.net_by_path.end())
                    domain = clock_db.findOrCreateDomain(net->second->source, sens.clock_edge);
            }

            // 2) Reuse an inferred clock already attached to this exact
            // declaration (other FFs in the same module may share it).
            if (!domain && !sens.clock_path.empty()) {
                for (auto& src : clock_db.sources) {
                    if (src->origin_signal == sens.clock_path) {
                        domain = clock_db.findOrCreateDomain(src.get(), sens.clock_edge);
                        break;
                    }
                }
            }

            // Module-level names are also used for unqualified SDC clocks.
            // A generate-local (or hierarchical) declaration is scoped.
            if (!domain && sens.clock_path == module_path + "." + sens.clock_name) {
                for (auto& src : clock_db.sources) {
                    const bool scoped_auto = src->type == ClockSource::Type::AutoDetected &&
                                             src->origin_signal.find('.') != std::string::npos;
                    if (src->origin_signal == sens.clock_name || (!scoped_auto && src->name == sens.clock_name)) {
                        domain = clock_db.findOrCreateDomain(src.get(), sens.clock_edge);
                        break;
                    }
                }
            }

            // 4) If clock not found in db, create an auto-detected source
            if (!domain) {
                auto src = std::make_unique<ClockSource>();
                src->id = "auto_ff_" + sens.clock_name;
                src->name = sens.clock_name;
                src->type = ClockSource::Type::AutoDetected;
                src->origin_signal = sens.clock_path.empty() ? inst_path + "." + sens.clock_name : sens.clock_path;
                auto* src_ptr = clock_db.addSource(std::move(src));
                domain = clock_db.findOrCreateDomain(src_ptr, sens.clock_edge);
            }

            // Create reset signal if present
            ResetSignal* reset_ptr = nullptr;
            if (!sens.reset_name.empty()) {
                auto reset = std::make_unique<ResetSignal>();
                reset->hier_path = inst_path + "." + sens.reset_name;
                reset->declared_path = sens.reset_path;
                reset->is_async = sens.reset_is_async;
                reset->polarity = sens.reset_polarity;
                reset_ptr = reset.get();
                clock_db.resets.push_back(std::move(reset));
            }

            // Collect variables assigned in this always_ff → these are FFs
            // Also collect per-variable fanin signals (RHS references)
            std::vector<std::string> assigned_vars;
            std::vector<FFAssignInfo> assign_infos;
            if (inner_stmt)
                collectAssignedVars(*inner_stmt, assigned_vars, assign_infos, {}, {}, block);

            std::string asyncLoadPath;
            std::vector<FFAssignInfo> resetLoads;
            if (events.size() == 2 && !multi_clock) {
                for (const auto& event : events) {
                    if (!event.is_scalar || (!event.is_posedge && !event.is_negedge) ||
                        event.signal_path == sens.clock_path)
                        continue;
                    if (const auto* asserted = resetBranches(*inner_stmt, event).asserted) {
                        std::vector<std::string> resetTargets;
                        collectAssignedVars(*asserted, resetTargets, resetLoads, {}, {}, block);
                        asyncLoadPath = event.signal_path;
                        break;
                    }
                }
            }

            const slang::ast::ValueSymbol* open_clock = nullptr;
            if (!assigned_vars.empty() && !multi_clock && (events.size() == 1 || !asyncLoadPath.empty()) &&
                !ClockTreeAnalyzer::isResetName(sens.clock_name)) {
                const auto event = std::ranges::find(events, sens.clock_path, &EventInfo::signal_path);
                if (event != events.end() && event->symbol && event->is_scalar &&
                    (event->is_posedge || event->is_negedge) && isOpenClockPort(*event->symbol))
                    open_clock = event->symbol;
            }

            if (assigned_vars.empty()) {
                // Fallback: create a single FF node for the entire block.
                // The body WAS walked but every LHS extraction produced
                // an empty name (e.g., bit-selects on packed structs not
                // yet supported, or all assignments were to parameters
                // and got filtered). Mark fanin_populated=true so
                // findNextFF treats this as "walked but no inputs"
                // (suspicious -> reject) rather than "library-cell stub
                // never walked" (accept). The library-cell stub path
                // creates FFs from Instance kind (lines ~400+), not from
                // ProceduralBlock kind, so it's a separate path and
                // remains fanin_populated=false.
                auto ff = std::make_unique<FFNode>();
                ff->hier_path = inst_path + ".__always_ff_" +
                    std::to_string(ff_nodes.size());
                ff->domain = domain;
                ff->clock_path = sens.clock_path;
                ff->reset = reset_ptr;
                ff->primitive_name = primitive_name;
                ff->module_path = module_path;
                ff->fanin_populated = true;
                ff->location = block.location;
                ff_nodes.push_back(std::move(ff));
            } else {
                for (auto& var_name : assigned_vars) {
                    auto ff = std::make_unique<FFNode>();
                    ff->hier_path = inst_path + "." + var_name;
                    ff->domain = domain;
                    ff->clock_path = sens.clock_path;
                    ff->reset = reset_ptr;
                    ff->primitive_name = primitive_name;
                    ff->module_path = module_path;
                    ff->location = block.location;
                    if (open_clock)
                        floating_clocks[open_clock].push_back(ff.get());

                    // Look up the slang VariableSymbol for `var_name` in
                    // the enclosing scope so we can record the bit width.
                    // Width feeds the wide-bus-CDC rule (Ac_cdc04) in
                    // sync_verifier.
                    const slang::ast::Symbol* reg = nullptr;
                    for (auto& sm : scope.members()) {
                        if (sm.kind != slang::ast::SymbolKind::Variable) continue;
                        if (std::string(sm.name) != var_name) continue;
                        auto& var = sm.as<slang::ast::VariableSymbol>();
                        reg = &var;
                        ff->location = var.location;
                        ff->declared_path = var.getHierarchicalPath();
                        auto& type = var.getType();
                        if (type.isIntegral()) {
                            ff->width = static_cast<int>(type.getBitWidth());
                        }
                        break;
                    }
                    if (ff->declared_path.empty()) {
                        for (const auto& ai : assign_infos) {
                            if (ai.lhs_name == var_name && !ai.declared_path.empty()) {
                                ff->declared_path = ai.declared_path;
                                ff->width = ai.lhs_width;
                                break;
                            }
                        }
                    }

                    bool directDataLoad = true;
                    unsigned possibleDecodeLoads = 0;
                    // Populate fanin_signals from all assignments to this variable
                    for (auto& ai : assign_infos) {
                        if (ai.lhs_name == var_name) {
                            std::vector<std::string> rhsSignals;
                            collectReferencedSignals(*ai.rhs, rhsSignals);
                            for (const auto& rhs : rhsSignals) {
                                if (std::find(ff->fanin_signals.begin(), ff->fanin_signals.end(), rhs) ==
                                    ff->fanin_signals.end())
                                    ff->fanin_signals.push_back(rhs);
                            }
                            for (const auto* guard : ai.guards)
                                collectReferencedSignals(*guard, ff->capture_conditions);
                            if (clock_db.sdc_loaded)
                                collectSetupInputPorts(ai, clock_db, ff->setup_input_ports);
                            // Reset and clear values load nothing; a hold
                            // (`q <= q`) loads only the flop itself.
                            const bool loads = std::any_of(rhsSignals.begin(), rhsSignals.end(),
                                                           [&](const std::string& rhs) { return rhs != var_name; });
                            if (loads) {
                                ff->load_guards.push_back(ai.path_guard);
                                const auto& value = ai.rhs->unwrapImplicitConversions();
                                directDataLoad &= value.kind == slang::ast::ExpressionKind::NamedValue &&
                                                  value.type->getBitWidth() == ff->width;
                                if (constantGuard(ai.path_guard) != false) {
                                    ++possibleDecodeLoads;
                                    if (ai.whole_register)
                                        ff->reset_decode_load = {ai.rhs, &block};
                                }
                            }
                        }
                    }
                    ff->direct_data_load = directDataLoad && !ff->load_guards.empty() && ff->fanin_signals.size() == 1;
                    const auto referencesSelf = [&](const std::vector<std::string>& signals) {
                        return std::find(signals.begin(), signals.end(), var_name) != signals.end();
                    };
                    if (reg && ff->width == 1 && !ff->load_guards.empty() &&
                        (referencesSelf(ff->fanin_signals) || referencesSelf(ff->capture_conditions)))
                        ff->self_clearing = updateWhenHigh(*inner_stmt, *reg) == HighBitUpdate::Clear;
                    if (reg && referencesSelf(ff->fanin_signals) &&
                        reg->as<slang::ast::VariableSymbol>().getType().isIntegral()) {
                        ff->reset_decode_update =
                            freeRunningUpdate(*inner_stmt, reg->as<slang::ast::VariableSymbol>(), sens, events, block);
                        ff->free_running_update = ff->reset_decode_update.has_value();
                    }
                    if (possibleDecodeLoads != 1 || ff->declared_path.empty())
                        ff->reset_decode_load = {};
                    if (!asyncLoadPath.empty()) {
                        slang::ast::EvalContext context(block);
                        for (const auto& load : resetLoads) {
                            if (load.lhs_name != var_name || constantGuard(load.path_guard) == false)
                                continue;
                            const auto value = load.rhs->eval(context);
                            if (value.isInteger() && !value.hasUnknown()) {
                                ff->async_reset_load_path = asyncLoadPath;
                                break;
                            }
                        }
                    }
                    // Mark that the always_ff body was walked. If
                    // fanin_signals is empty AFTER this walk, the FF
                    // genuinely has no runtime data inputs (e.g., its
                    // only assignment is to a parameter which was
                    // filtered) -- distinct from "fanin not collected
                    // because we didn't walk the body".
                    ff->fanin_populated = true;

                    ff_nodes.push_back(std::move(ff));
                }
            }
        }

        // Library cell FF recognition: check instance definition name for FF patterns
        if (member.kind == slang::ast::SymbolKind::Instance) {
            auto& child_inst = member.as<slang::ast::InstanceSymbol>();
            auto& def = child_inst.getDefinition();
            std::string def_name(def.name);
            std::string def_lower = def_name;
            std::transform(def_lower.begin(), def_lower.end(),
                           def_lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            bool is_lib_ff = false;
            // Use alpha-boundary matching to avoid false positives
            // e.g., "fd" should match "FD1", "FDRE" but not "FIFO_DATA"
            for (auto& pat : {"dff", "sdff", "dffr", "fdre", "fdce", "fdrse"}) {
                size_t plen = std::strlen(pat);
                auto pos = def_lower.find(pat);
                while (pos != std::string::npos) {
                    bool start_ok = (pos == 0 || !std::isalpha(static_cast<unsigned char>(def_lower[pos - 1])));
                    size_t end = pos + plen;
                    bool end_ok = (end == def_lower.size() || !std::isalpha(static_cast<unsigned char>(def_lower[end])));
                    if (start_ok && end_ok) { is_lib_ff = true; break; }
                    pos = def_lower.find(pat, pos + 1);
                }
                if (is_lib_ff) break;
            }

            // Also check for (* cdc_ff *) attribute
            if (!is_lib_ff) {
                auto attrs = child_inst.getParentScope()->getCompilation().getAttributes(child_inst);
                for (auto* attr : attrs) {
                    if (attr->name == "cdc_ff") {
                        is_lib_ff = true;
                        break;
                    }
                }
            }

            if (is_lib_ff) {
                std::string child_path = inst_path + "." + std::string(child_inst.name);
                // Try to find clock domain from port connections
                ClockDomain* domain = nullptr;
                for (auto* conn : child_inst.getPortConnections()) {
                    if (!conn) continue;
                    std::string port_name(conn->port.name);
                    std::string lower_port = port_name;
                    std::transform(lower_port.begin(), lower_port.end(),
                                   lower_port.begin(),
                        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ClockTreeAnalyzer::isClockName(lower_port)) {
                        auto* expr = conn->getExpression();
                        if (expr) {
                            std::string clk_sig = extractSignalName(*expr);
                            if (!clk_sig.empty()) {
                                for (auto& src : clock_db.sources) {
                                    if (src->origin_signal == clk_sig ||
                                        src->name == clk_sig) {
                                        domain = clock_db.findOrCreateDomain(
                                            src.get(), Edge::Posedge);
                                        break;
                                    }
                                }
                            }
                        }
                        break;
                    }
                }

                auto ff = std::make_unique<FFNode>();
                ff->hier_path = child_path;
                ff->domain = domain;
                ff->primitive_name = def_name;
                ff->module_path = child_path;
                ff->location = child_inst.location;
                ff_nodes.push_back(std::move(ff));
            } else {
                // Recurse into child instances (non-library cells)
                processInstance(child_inst, inst_path, def_name, clock_db, ff_nodes, latch_warnings, errors,
                                floating_clocks);
            }
        }

        // Recurse into generate blocks
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (!gen.isUninstantiated) {
                std::string gen_name = gen.getExternalName();
                std::string gen_path = inst_path;
                if (!gen_name.empty())
                    gen_path = inst_path + "." + gen_name;
                processMembers(gen, gen_path, module_path, primitive_name, clock_db, ff_nodes, latch_warnings, errors,
                               floating_clocks);
            }
        }

        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (entry && !entry->isUninstantiated) {
                    processMembers(*entry, entry->getHierarchicalPath(), module_path, primitive_name, clock_db,
                                   ff_nodes, latch_warnings, errors, floating_clocks);
                }
            }
        }
    }
}

void FFClassifier::analyze() {
    auto& root = compilation_.getRoot();
    FloatingClockCandidates floating_clocks;

    for (auto& member : root.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            auto& inst = member.as<slang::ast::InstanceSymbol>();
            auto& def = inst.getDefinition();
            processInstance(inst, "", std::string(def.name), clock_db_, ff_nodes_, latch_warnings_, errors_,
                            floating_clocks);
        }
    }
    confirmFloatingClocks(root, floating_clocks);
}

const std::vector<std::unique_ptr<FFNode>>& FFClassifier::getFFNodes() const {
    return ff_nodes_;
}

std::vector<std::unique_ptr<FFNode>> FFClassifier::releaseFFNodes() {
    return std::move(ff_nodes_);
}

const std::vector<LatchWarning>& FFClassifier::getLatchWarnings() const {
    return latch_warnings_;
}

const std::vector<FFClassificationError>& FFClassifier::getErrors() const {
    return errors_;
}

} // namespace sv_cdccheck
