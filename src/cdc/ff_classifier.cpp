#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ast_utils.h"
#include "InputDrivers.h"

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/LSPUtilities.h"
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
    bool has_iff = false;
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
    info.has_iff = sec.iffCondition != nullptr;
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

namespace {

using namespace slang::ast;

bool isFourStateBit(const Type& type) {
    return type.isIntegral() && type.getBitWidth() == 1 && type.isFourState();
}

const ValueSymbol* localClockBit(const Expression& expr) {
    const auto* ref = expr.unwrapImplicitConversions().as_if<NamedValueExpression>();
    return ref && isFourStateBit(*expr.type) && isFourStateBit(ref->symbol.getType()) ? &ref->symbol : nullptr;
}

// Index the enclosing module's explicit continuous assignments, including
// generate scopes that can assign a signal declared outside the block.
struct ClockRenames : ASTVisitor<ClockRenames, false, false> {
    std::unordered_map<const ValueSymbol*, const AssignmentExpression*> assignments;

    void handle(const InstanceSymbol&) {}

    void handle(const GenerateBlockSymbol& block) {
        if (!block.isUninstantiated)
            visitDefault(block);
    }

    void handle(const ContinuousAssignSymbol& drive) {
        const auto* assign = drive.getAssignment().as_if<AssignmentExpression>();
        const auto* target = assign ? localClockBit(assign->left()) : nullptr;
        if (!target)
            return;
        const auto* rename = drive.getDelay() || assign->timingControl ? nullptr : assign;
        auto [it, inserted] = assignments.try_emplace(target, rename);
        if (!inserted)
            it->second = nullptr;
    }
};

// InputDrivers follows collapsed net ports within each top instance. Extend
// that check across roots and for hookups whose port shape is opaque.
class ClockPortDriverCheck : public ASTVisitor<ClockPortDriverCheck, false, false> {
public:
    ClockPortDriverCheck(const RootSymbol& root, const std::vector<connect::InputDrivers>& drivers)
        : drivers_(drivers), context_(root) {
        root.visit(*this);
        std::vector<const ValueSymbol*> pending(blocked_.begin(), blocked_.end());
        while (!pending.empty()) {
            const auto* receiver = pending.back();
            pending.pop_back();
            if (const auto it = upstream_.find(receiver); it != upstream_.end()) {
                for (const auto* sender : it->second)
                    if (blocked_.insert(sender).second)
                        pending.push_back(sender);
            }
        }
    }

    std::unordered_set<const ValueSymbol*> takeBlocked() { return std::move(blocked_); }

    void handle(const GenerateBlockSymbol& block) {
        if (!block.isUninstantiated)
            visitDefault(block);
    }

    void handle(const CompilationUnitSymbol& unit) {
        // Unit-scope tasks may reach into any top instance.
        auto visitor =
            makeVisitor([](auto&, const InstanceSymbol&) {},
                        [&](auto&, const HierarchicalValueExpression& ref) { blocked_.insert(&ref.symbol); });
        unit.visit(visitor);
    }

    void handle(const UninstantiatedDefSymbol& inst) {
        for (const auto* port : inst.getPortConnections())
            blockReferences(*port);
    }

    void handle(const ClockVarSymbol& clock_var) {
        if (clock_var.direction != ArgumentDirection::In)
            if (const auto* expr = clock_var.getInitializer())
                blockReferences(*expr);
    }

    void handle(const PortSymbol& port) {
        if (!port.internalSymbol && !port.isNullPort)
            if (const auto* expr = port.getInternalExpr())
                blockReferences(*expr);
    }

    void handle(const InstanceSymbol& inst) {
        for (const auto* conn : inst.getPortConnections()) {
            const auto* expr = conn->getExpression();
            if (!expr)
                continue;
            const auto* port = conn->port.as_if<PortSymbol>();
            if (!port) {
                if (const auto* multi = conn->port.as_if<MultiPortSymbol>();
                    multi && multi->direction != ArgumentDirection::In)
                    blockReferences(*expr);
                continue;
            }
            const auto* formal = port->internalSymbol ? port->internalSymbol->as_if<NetSymbol>() : nullptr;
            if (!formal || (port->direction != ArgumentDirection::In && port->direction != ArgumentDirection::Out))
                continue;
            const auto* assign = expr->as_if<AssignmentExpression>();
            const auto& actual = assign ? assign->left() : *expr;
            const bool input = port->direction == ArgumentDirection::In;
            LSPUtilities::expandIndirectLSPs(
                scratch_, actual, context_, [&](const ValueSymbol& symbol, const Expression&, bool written) {
                    const auto* external = symbol.as_if<NetSymbol>();
                    if (!written || !external)
                        return;
                    const auto* receiver = input ? formal : external;
                    upstream_[receiver].push_back(input ? external : formal);
                    if (drivers_.size() > 1 && std::ranges::any_of(drivers_, [&](const auto& drivers) {
                            return std::ranges::any_of(drivers.writes(*receiver),
                                                       [&](const auto* write) { return input || write != &actual; });
                        }))
                        blocked_.insert(receiver);
                });
        }
        visitDefault(inst);
    }

private:
    const std::vector<connect::InputDrivers>& drivers_;
    EvalContext context_;
    slang::BumpAllocator scratch_;
    std::unordered_set<const ValueSymbol*> blocked_;
    std::unordered_map<const ValueSymbol*, std::vector<const ValueSymbol*>> upstream_;

    void blockReferences(const auto& expr) {
        auto visitor =
            makeVisitor([&](auto&, const NamedValueExpression& ref) { blocked_.insert(&ref.symbol); },
                        [&](auto&, const HierarchicalValueExpression& ref) { blocked_.insert(&ref.symbol); });
        expr.visit(visitor);
    }
};

class OpenClockFinder {
public:
    explicit OpenClockFinder(const RootSymbol& root) : root_(root) {}

    const ValueSymbol* find(const ValueSymbol& signal) {
        std::vector<std::pair<const ValueSymbol*, const Expression*>> pending;
        const ValueSymbol* origin = nullptr;
        for (const auto* current = &signal; current;) {
            auto [entry, inserted] = origins_.try_emplace(current, nullptr);
            // A null provisional entry also cuts cycles in the rename graph.
            if (!inserted) {
                origin = entry->second;
                break;
            }
            const auto hop = upstream(*current);
            if (!hop)
                break;
            pending.emplace_back(current, hop->assignment);
            if (!hop->previous)
                origin = current;
            current = hop->previous;
        }
        for (auto it = pending.rbegin(); it != pending.rend(); ++it) {
            if (origin && !hasOnlyExpectedDriver(*it->first, it->second))
                origin = nullptr;
            origins_.at(it->first) = origin;
        }
        return origin;
    }

private:
    struct Hop {
        const ValueSymbol* previous;
        const Expression* assignment = nullptr;
    };

    const RootSymbol& root_;
    std::unordered_map<const ValueSymbol*, const ValueSymbol*> origins_;
    std::unordered_map<const InstanceBodySymbol*, ClockRenames> renames_;
    std::vector<connect::InputDrivers> drivers_;
    std::unordered_set<const ValueSymbol*> blocked_ports_;

    // Only follow whole, local one-bit names. Expression drivers, changes
    // of width or state, and output/ref/inout ports end the proof.
    std::optional<Hop> upstream(const ValueSymbol& signal) {
        if (!isFourStateBit(signal.getType()))
            return std::nullopt;
        const auto* scope = signal.getParentScope();
        const auto* body = scope ? scope->getContainingInstance() : nullptr;
        const auto* inst = body ? body->parentInstance : nullptr;
        if (!inst || !inst->isModule())
            return std::nullopt;
        const auto* net = signal.as_if<NetSymbol>();
        if (net) {
            const auto kind = net->netType.netKind;
            if ((kind != NetType::Wire && kind != NetType::Tri && kind != NetType::UWire) || net->getDelay())
                return std::nullopt;
        } else if (signal.kind != SymbolKind::Variable || signal.getInitializer()) {
            return std::nullopt;
        }

        if (const auto* ref = signal.getFirstPortBackref()) {
            const auto& port = *ref->port;
            if (scope != body || inst->isTopLevel() || ref->getNextBackreference() || signal.getInitializer() ||
                port.direction != ArgumentDirection::In || port.isNullPort || port.internalSymbol != &signal ||
                !isFourStateBit(port.getType()))
                return std::nullopt;
            const auto* connection = inst->getPortConnection(port);
            if (!connection)
                return std::nullopt;
            const auto* parent = inst->getParentScope()->getContainingInstance();
            if (const auto* actual = connection->getExpression()) {
                const auto* previous = localClockBit(*actual);
                if (previous && parent && previous->getParentScope()->getContainingInstance() == parent)
                    return Hop{previous};
            } else if (!port.hasInitializer() && inst->getDefinition().unconnectedDrive == UnconnectedDrive::None &&
                       (!parent || parent->getDefinition().unconnectedDrive == UnconnectedDrive::None)) {
                return Hop{nullptr};
            }
            return std::nullopt;
        }

        const auto* rhs = signal.getInitializer();
        const Expression* site = nullptr;
        if (!rhs) {
            auto [index, inserted] = renames_.try_emplace(body);
            if (inserted)
                body->visit(index->second);
            const auto& assignments = index->second.assignments;
            const auto it = assignments.find(&signal);
            if (it == assignments.end() || !it->second)
                return std::nullopt;
            rhs = &it->second->right();
            site = &it->second->left();
        }
        const auto* previous = localClockBit(*rhs);
        if (previous && previous->getParentScope()->getContainingInstance() == body)
            return Hop{previous, site};
        return std::nullopt;
    }

    bool hasOnlyExpectedDriver(const ValueSymbol& signal, const Expression* assignment) {
        // A connected clock never needs a whole-design write scan.
        if (drivers_.empty()) {
            for (const auto* top : root_.topInstances)
                drivers_.emplace_back().collect(*top);
            blocked_ports_ = ClockPortDriverCheck(root_, drivers_).takeBlocked();
        }
        if (blocked_ports_.contains(&signal))
            return false;
        bool foundAssignment = false;
        for (const auto& drivers : drivers_) {
            if (drivers.mayBackdrive(signal))
                return false;
            for (const auto* write : drivers.writes(signal)) {
                if (write != assignment)
                    return false;
                foundAssignment = true;
            }
        }
        return foundAssignment == (assignment != nullptr);
    }
};

std::optional<bool> knownBit(const Expression& expr, EvalContext& context) {
    const auto value = expr.eval(context);
    if (!value.isInteger() || value.hasUnknown() || value.integer().getBitWidth() != 1)
        return std::nullopt;
    return exactlyEqual(value.integer()[0], slang::logic_t(true));
}

class StablePulseControls {
public:
    explicit StablePulseControls(const RootSymbol& root) : root_(root) {}

    std::optional<bool> value(const ValueSymbol& signal) {
        auto [entry, inserted] = values_.try_emplace(&signal);
        if (inserted)
            entry->second = findValue(signal);
        return entry->second;
    }

    bool isOnlyWriter(const ValueSymbol& signal, const ProceduralBlockSymbol& process) {
        return drivers().writtenOnlyBy(signal, process);
    }

private:
    const RootSymbol& root_;
    std::optional<connect::InputDrivers> drivers_;
    std::unordered_map<const ValueSymbol*, std::optional<bool>> values_;

    const connect::InputDrivers& drivers() {
        if (!drivers_)
            drivers_.emplace().collect(root_);
        return *drivers_;
    }

    std::optional<bool> findValue(const ValueSymbol& signal) {
        // Limit the proof to a local declaration or its own plain continuous
        // driver. Ports can introduce drivers outside the declaring scope.
        if (signal.getFirstPortBackref())
            return std::nullopt;
        const auto* initializer = signal.getInitializer();
        const auto* rhs = initializer;
        if (const auto* net = signal.as_if<NetSymbol>()) {
            const auto kind = net->netType.netKind;
            const auto [strength0, strength1] = net->getDriveStrength();
            if ((kind != NetType::Wire && kind != NetType::Tri && kind != NetType::UWire) || net->getDelay() ||
                strength0 || strength1)
                return std::nullopt;
            if (!rhs)
                rhs = continuousValue(*net);
        } else {
            const auto& var = signal.as<VariableSymbol>();
            if (!var.flags.has(VariableFlags::Const) || var.lifetime != VariableLifetime::Static)
                return std::nullopt;
        }
        if (!rhs)
            return std::nullopt;
        EvalContext context(signal);
        const auto bit = knownBit(*rhs, context);
        if (!bit || drivers().mayBackdrive(signal) || (initializer && !drivers().writes(signal).empty()))
            return std::nullopt;
        return bit;
    }

    const Expression* continuousValue(const NetSymbol& net) {
        const auto writes = drivers().writes(net);
        if (writes.size() != 1 || !writes.front()->as_if<NamedValueExpression>())
            return nullptr;
        for (const auto& drive : net.getParentScope()->membersOfType<ContinuousAssignSymbol>()) {
            const auto* assign = drive.getAssignment().as_if<AssignmentExpression>();
            if (!assign || &assign->left() != writes.front())
                continue;
            const auto [strength0, strength1] = drive.getDriveStrength();
            if (!drive.getDelay() && !assign->timingControl && !strength0 && !strength1)
                return &assign->right();
            break;
        }
        return nullptr;
    }
};

struct FFSourceChecks {
    explicit FFSourceChecks(const RootSymbol& root) : floatingClocks(root), stablePulseControls(root) {}

    OpenClockFinder floatingClocks;
    StablePulseControls stablePulseControls;
};

} // namespace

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

struct BitTest {
    const slang::ast::ValueSymbol* symbol = nullptr;
    bool inverted = false;
};

static BitTest bitTest(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    if (!expr.type->isIntegral() || expr.type->getBitWidth() != 1)
        return {};
    const auto* operand = &expr.unwrapImplicitConversions();
    const auto* unary = operand->as_if<UnaryExpression>();
    if (unary && (unary->op == UnaryOperator::LogicalNot || unary->op == UnaryOperator::BitwiseNot))
        operand = &unary->operand().unwrapImplicitConversions();
    const auto* named = operand->as_if<NamedValueExpression>();
    if (!named || (named->symbol.kind != SymbolKind::Variable && named->symbol.kind != SymbolKind::Net))
        return {};
    const auto& type = named->symbol.getType();
    return type.isIntegral() && type.getBitWidth() == 1 ? BitTest{&named->symbol, unary != nullptr} : BitTest{};
}

static BitTest bitTest(const slang::ast::ConditionalStatement& cond) {
    if (cond.conditions.size() != 1 || cond.conditions.front().pattern)
        return {};
    return bitTest(*cond.conditions.front().expr);
}

// A simple shared always_ff can write other registers alongside the pulse.
// Reject multiple potential updates to the pulse or unsupported statements.
static const slang::ast::Statement* pulseStatement(const slang::ast::Statement* stmt, const slang::ast::Symbol& reg) {
    using namespace slang::ast;
    if (!stmt)
        return nullptr;
    const auto& body = unwrapSingleStatement(*stmt);
    const auto* list = body.as_if<StatementList>();
    if (!list)
        return &body;
    const Statement* update = nullptr;
    for (const auto* child : list->list) {
        const auto& item = unwrapSingleStatement(*child);
        const auto* expr = item.as_if<ExpressionStatement>();
        const auto* assign = expr ? expr->expr.as_if<AssignmentExpression>() : nullptr;
        const auto* lhs = assign ? assign->left().as_if<NamedValueExpression>() : nullptr;
        if (lhs && &lhs->symbol != &reg) {
            if (const auto* rhs = wholeRegisterUpdate(item, lhs->symbol); rhs && isPureWiring(*rhs))
                continue;
        }
        if (update)
            return nullptr;
        update = &item;
    }
    return update;
}

static bool isBitUpdate(const slang::ast::Statement* stmt, const slang::ast::Symbol& reg,
                        slang::ast::EvalContext& context, bool bit) {
    const auto* update = pulseStatement(stmt, reg);
    const auto* rhs = update ? wholeRegisterUpdate(*update, reg) : nullptr;
    return rhs && knownBit(*rhs, context) == bit;
}

static bool activeLowPulse(const slang::ast::Statement& stmt, const slang::ast::VariableSymbol& reg,
                           const SensitivityInfo& sensitivity, const std::vector<EventInfo>& events,
                           const slang::ast::ProceduralBlockSymbol& owner, StablePulseControls& stableControls) {
    using namespace slang::ast;
    if (!reg.getType().isIntegral() || std::ranges::any_of(events, &EventInfo::has_iff))
        return false;
    const auto clock = std::ranges::find(events, sensitivity.clock_path, &EventInfo::signal_path);
    if (clock == events.end() || !clock->is_scalar || (!clock->is_posedge && !clock->is_negedge))
        return false;
    const auto* outer = unwrapSingleStatement(stmt).as_if<ConditionalStatement>();
    if (!outer)
        return false;
    const auto reset = bitTest(*outer);
    if (!reset.symbol || reset.symbol == &reg || reset.symbol->getHierarchicalPath() == sensitivity.clock_path)
        return false;

    EvalContext context(owner);
    ResetBranches branches;
    if (events.size() == 2 && sensitivity.reset_is_async) {
        const auto event = std::ranges::find(events, reset.symbol, &EventInfo::symbol);
        if (event == events.end() || event->signal_path != sensitivity.reset_path ||
            (!event->is_posedge && !event->is_negedge))
            return false;
        branches = resetBranches(stmt, *event);
    } else if (events.size() == 1 && ClockTreeAnalyzer::isResetName(std::string(reset.symbol->name))) {
        branches = {&outer->ifTrue, outer->ifFalse};
        if (!isBitUpdate(branches.asserted, reg, context, true))
            std::swap(branches.asserted, branches.released);
    }

    if (!isBitUpdate(branches.asserted, reg, context, true))
        return false;
    const auto* update = pulseStatement(branches.released, reg);
    if (!update)
        return false;
    const auto canBe = [&](BitTest test, bool exprValue) {
        const auto value = stableControls.value(*test.symbol);
        return !value || (*value != test.inverted) == exprValue;
    };
    const bool releaseWhenTrue = branches.released == &outer->ifTrue;
    const auto canTrigger = [&](BitTest test, bool exprValue) {
        return test.symbol && test.symbol != &reg && test.symbol != reset.symbol &&
               test.symbol->getHierarchicalPath() != sensitivity.clock_path && canBe(test, exprValue) &&
               canBe(reset, releaseWhenTrue) && stableControls.isOnlyWriter(reg, owner);
    };
    if (const auto* cond = update->as_if<ConditionalStatement>()) {
        const auto test = bitTest(*cond);
        if (test.symbol != &reg)
            return false;
        const auto* low = test.inverted ? &cond->ifTrue : cond->ifFalse;
        const auto* high = pulseStatement(test.inverted ? cond->ifFalse : &cond->ifTrue, reg);
        if (!high || !isBitUpdate(low, reg, context, true))
            return false;
        if (const auto* rhs = wholeRegisterUpdate(*high, reg))
            return canTrigger(bitTest(*rhs), false);
        const auto* trigger = high->as_if<ConditionalStatement>();
        return trigger && isBitUpdate(&trigger->ifTrue, reg, context, false) &&
               (!trigger->ifFalse || isBitUpdate(trigger->ifFalse, reg, context, true)) &&
               canTrigger(bitTest(*trigger), true);
    }

    const auto* rhs = wholeRegisterUpdate(*update, reg);
    const auto* binary = rhs ? rhs->unwrapImplicitConversions().as_if<BinaryExpression>() : nullptr;
    if (!binary || (binary->op != BinaryOperator::BinaryOr && binary->op != BinaryOperator::LogicalOr))
        return false;
    const auto left = bitTest(binary->left());
    const auto right = bitTest(binary->right());
    return (left.symbol == &reg && left.inverted && canTrigger(right, false)) ||
           (right.symbol == &reg && right.inverted && canTrigger(left, false));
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
                            std::vector<FFClassificationError>& errors, FFSourceChecks& source_checks);

static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, ClockDatabase& clock_db,
                           std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                           std::vector<FFClassificationError>& errors, FFSourceChecks& source_checks);

// Walk an instance and extract FFs from always_ff blocks
static void processInstance(const slang::ast::InstanceSymbol& inst, const std::string& prefix,
                            const std::string& primitive_name, ClockDatabase& clock_db,
                            std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                            std::vector<FFClassificationError>& errors, FFSourceChecks& source_checks) {
    std::string inst_path = prefix.empty() ?
        std::string(inst.name) : prefix + "." + std::string(inst.name);

    processMembers(inst.body, inst_path, inst_path, primitive_name, clock_db, ff_nodes, latch_warnings, errors,
                   source_checks);
}

// Walk members of any scope (InstanceBody, GenerateBlock, etc.)
static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, ClockDatabase& clock_db,
                           std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                           std::vector<FFClassificationError>& errors, FFSourceChecks& source_checks) {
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

            std::string open_clock;
            if (!assigned_vars.empty() && !multi_clock && (events.size() == 1 || !asyncLoadPath.empty()) &&
                !ClockTreeAnalyzer::isResetName(sens.clock_name)) {
                const auto event = std::ranges::find(events, sens.clock_path, &EventInfo::signal_path);
                if (event != events.end() && event->symbol && event->is_scalar &&
                    (event->is_posedge || event->is_negedge)) {
                    if (const auto* source = source_checks.floatingClocks.find(*event->symbol))
                        open_clock = source->getHierarchicalPath();
                }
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
                    ff->floating_clock_source = open_clock;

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
                    if (reg && ff->width == 1 && !multi_clock &&
                        (referencesSelf(ff->fanin_signals) || referencesSelf(ff->capture_conditions)))
                        ff->active_low_self_clearing =
                            activeLowPulse(*inner_stmt, reg->as<slang::ast::VariableSymbol>(), sens, events, block,
                                           source_checks.stablePulseControls);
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
                                source_checks);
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
                               source_checks);
            }
        }

        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (entry && !entry->isUninstantiated) {
                    processMembers(*entry, entry->getHierarchicalPath(), module_path, primitive_name, clock_db,
                                   ff_nodes, latch_warnings, errors, source_checks);
                }
            }
        }
    }
}

void FFClassifier::analyze() {
    auto& root = compilation_.getRoot();
    FFSourceChecks source_checks(root);

    for (auto& member : root.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            auto& inst = member.as<slang::ast::InstanceSymbol>();
            auto& def = inst.getDefinition();
            processInstance(inst, "", std::string(def.name), clock_db_, ff_nodes_, latch_warnings_, errors_,
                            source_checks);
        }
    }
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
