#include "CdcRunnerUtils.h"
#include "ContinuousAssignment.h"
#include "InlineWaiver.h"
#include "InputDrivers.h"

#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/sdc_parser.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/crossing_detector.h"
#include "sv-cdccheck/sync_verifier.h"
#include "sv-cdccheck/report_generator.h"
#include "sv-cdccheck/waiver.h"
#include "sv-cdccheck/clock_yaml_parser.h"

#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/ParameterSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/types/NetType.h>
#include <slang/ast/types/Type.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/Expression.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/LiteralExpressions.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/MiscStatements.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include <yaml-cpp/yaml.h>

namespace fs = std::filesystem;

namespace cdccli {

namespace {

// Built-in defaults for the safe-cell registry. Extended with the
// user-supplied --sync-cell / --glitch-free-mux-cell entries and any
// names from --cdc-config <yaml>.
const std::unordered_set<std::string>& defaultSafeMuxCells() {
    static const std::unordered_set<std::string> kCells = {
        "BUFGCTRL",            // Xilinx 7-series glitch-free clock mux
        "BUFGMUX",             // Xilinx Spartan-style mux
        "ICG_MUX",             // generic ASIC ICG-based mux primitive
        "prim_clock_mux2",     // OpenTitan prim
        "pulp_clock_mux2",     // pulp-platform prim
        "pulp_clock_inverter"
    };
    return kCells;
}

const std::unordered_set<std::string>& defaultSafeSyncCells() {
    static const std::unordered_set<std::string> kCells = {
        "prim_flop_2sync",     // OpenTitan prim
        "prim_pulse_sync",
        "sync",                // pulp-platform common_cells
        "sync_2ff",            // generic 2-flop synchroniser
        "sync_3ff"
    };
    return kCells;
}

std::optional<uint64_t> parameterValue(const slang::ast::InstanceSymbol& child, std::string_view name) {
    for (const auto* parameter : child.body.getParameters()) {
        if (!parameter || parameter->symbol.name != name || parameter->symbol.kind != slang::ast::SymbolKind::Parameter)
            continue;
        const auto& value = parameter->symbol.as<slang::ast::ParameterSymbol>().getValue();
        if (!value.isInteger() || value.hasUnknown())
            return std::nullopt;
        return value.integer().as<uint64_t>();
    }
    return std::nullopt;
}

const slang::ast::Expression* connectedPort(const slang::ast::InstanceSymbol& child, std::string_view name,
                                            slang::ast::ArgumentDirection direction, uint64_t width = 1) {
    using namespace slang::ast;
    const auto* symbol = child.body.findPort(name);
    const auto* port = symbol ? symbol->as_if<PortSymbol>() : nullptr;
    if (!port || port->direction != direction || !port->getType().isIntegral() ||
        port->getType().getBitWidth() != width)
        return nullptr;
    const auto* connection = child.getPortConnection(*port);
    const auto* actual = connection ? connection->getExpression() : nullptr;
    return actual && actual->kind != ExpressionKind::EmptyArgument ? actual : nullptr;
}

std::optional<sv_cdccheck::ReqAckDataContract> reqAckDataContract(const slang::ast::InstanceSymbol& child,
                                                                  const std::string& path) {
    const auto width = parameterValue(child, "Width");
    const auto direction = parameterValue(child, "DataSrc2Dst");
    const auto dataReg = parameterValue(child, "DataReg");
    const auto reqStability = parameterValue(child, "EnReqStabA");
    if (!width || *width == 0 || *width > std::numeric_limits<uint32_t>::max() || !direction || *direction > 1 ||
        !dataReg || *dataReg != 0 || !reqStability || *reqStability > 1)
        return std::nullopt;

    using Direction = slang::ast::ArgumentDirection;
    if (!connectedPort(child, "clk_src_i", Direction::In) || !connectedPort(child, "rst_src_ni", Direction::In) ||
        !connectedPort(child, "clk_dst_i", Direction::In) || !connectedPort(child, "rst_dst_ni", Direction::In) ||
        !connectedPort(child, "src_req_i", Direction::In) || !connectedPort(child, "src_ack_o", Direction::Out) ||
        !connectedPort(child, "dst_req_o", Direction::Out) || !connectedPort(child, "dst_ack_i", Direction::In) ||
        !connectedPort(child, "data_i", Direction::In, *width) ||
        !connectedPort(child, "data_o", Direction::Out, *width))
        return std::nullopt;
    return sv_cdccheck::ReqAckDataContract{path, *direction == 1, static_cast<uint32_t>(*width)};
}

using RegisterByPath = std::unordered_map<std::string, const sv_cdccheck::FFNode*>;

const slang::ast::ValueSymbol* directValue(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    if (expr.kind == ExpressionKind::NamedValue || expr.kind == ExpressionKind::HierarchicalValue)
        return &expr.as<ValueExpressionBase>().symbol;
    return nullptr;
}

const slang::ast::ValueSymbol* directBit(const slang::ast::Expression& expr) {
    return expr.type->isIntegral() && expr.type->getBitWidth() == 1 ? directValue(expr) : nullptr;
}

class ReqAckDrivers {
public:
    ReqAckDrivers(const slang::ast::RootSymbol& root, const slang::ast::InstanceSymbol& top,
                  const sv_cdccheck::ClockDatabase& clocks, bool inputWitnesses)
        : root_(root), top_(top), clocks_(clocks), inputWitnesses_(inputWitnesses) {}

    const slang::ast::Expression* findContinuousDriver(const slang::ast::ValueSymbol& signal) {
        auto [entry, inserted] = bySignal_.try_emplace(&signal, nullptr);
        if (inserted)
            entry->second = findUncached(signal);
        return entry->second;
    }

    const sv_cdccheck::FFNode* sourceRegister(const slang::ast::ValueSymbol* signal, uint32_t width,
                                              const RegisterByPath& registers) {
        std::unordered_set<const slang::ast::ValueSymbol*> visited;
        while (signal && signal->getType().isIntegral() && signal->getType().getBitWidth() == width &&
               visited.insert(signal).second) {
            if (const auto entry = registers.find(signal->getHierarchicalPath()); entry != registers.end())
                return entry->second && !driverInventory().mayBackdrive(*signal) ? entry->second : nullptr;

            // Only a whole-value rename preserves the source register's update.
            const auto* driver = findContinuousDriver(*signal);
            const auto* source = driver ? directValue(*driver) : nullptr;
            if (!source || source->getType().isFourState() != signal->getType().isFourState())
                return nullptr;
            signal = source;
        }
        return nullptr;
    }

    bool isFreeInput(const slang::ast::ValueSymbol& signal) {
        using namespace slang::ast;
        if (!inputWitnesses_ || signal.getParentScope() != &top_.body || signal.getInitializer() ||
            clocks_.net_by_path.contains(signal.getHierarchicalPath()))
            return false;
        const auto* ref = signal.getFirstPortBackref();
        if (!ref || ref->getNextBackreference() || ref->port->direction != ArgumentDirection::In ||
            ref->port->internalSymbol != &signal || ref->port->hasInitializer())
            return false;
        if (const auto* net = signal.as_if<NetSymbol>()) {
            if (net->netType.netKind != NetType::Wire || net->getDelay())
                return false;
        } else if (signal.kind != SymbolKind::Variable) {
            return false;
        }
        const auto& facts = driverInventory();
        return facts.writes(signal).empty() && !facts.mayBackdrive(signal);
    }

private:
    const slang::ast::RootSymbol& root_;
    const slang::ast::InstanceSymbol& top_;
    const sv_cdccheck::ClockDatabase& clocks_;
    bool inputWitnesses_;
    std::optional<connect::InputDrivers> drivers_;

    const connect::InputDrivers& driverInventory() {
        if (!drivers_)
            drivers_.emplace().collect(root_);
        return *drivers_;
    }
    std::unordered_map<const slang::ast::ValueSymbol*, const slang::ast::Expression*> bySignal_;

    const slang::ast::Expression* findUncached(const slang::ast::ValueSymbol& signal) {
        using namespace slang::ast;
        const auto* scope = signal.getParentScope();
        if (!scope || !signal.getType().isIntegral())
            return nullptr;
        for (auto ref = signal.getFirstPortBackref(); ref; ref = ref->getNextBackreference())
            if (ref->port->direction != ArgumentDirection::Out)
                return nullptr;

        const auto* net = signal.as_if<NetSymbol>();
        if (net) {
            const auto kind = net->netType.netKind;
            const auto [strength0, strength1] = net->getDriveStrength();
            if ((kind != NetType::Wire && kind != NetType::Tri && kind != NetType::UWire) || net->getDelay() ||
                strength0 || strength1)
                return nullptr;
        } else if (signal.kind != SymbolKind::Variable || signal.getInitializer()) {
            return nullptr;
        }

        const auto* value = net ? net->getInitializer() : nullptr;
        const Expression* site = nullptr;
        for (const auto& member : scope->members()) {
            const auto* drive = member.as_if<ContinuousAssignSymbol>();
            if (!drive)
                continue;
            const auto* assign = svlens::continuousAssignment(member);
            if (!assign || directValue(assign->left()) != &signal)
                continue;
            const auto [strength0, strength1] = drive->getDriveStrength();
            if (value || drive->getDelay() || assign->timingControl || strength0 || strength1)
                return nullptr;
            value = &assign->right();
            site = &assign->left();
        }
        if (!value)
            return nullptr;

        // Verify the candidate against elaborated writes, including port
        // drivers, procedural writes and nets driven through backreferences.
        const auto& facts = driverInventory();
        const auto writes = facts.writes(signal);
        if (facts.mayBackdrive(signal) || (site ? writes.size() != 1 || writes.front() != site : !writes.empty()))
            return nullptr;
        return value;
    }
};

// For a conditional inversion, hold all caller inputs fixed while evaluating
// both REQ levels. Non-primary or unverified values remain unknown.
struct AckEnvironment {
    static constexpr size_t maxInputs = 4;
    const slang::ast::ValueSymbol& request;
    ReqAckDrivers& drivers;
    const slang::ast::ValueSymbol* releasedReset = nullptr;
    std::vector<const slang::ast::ValueSymbol*> inputs;
    std::optional<unsigned> values;
    bool requestHigh = false;
    unsigned budget = 256;
};

std::optional<bool> evaluateAck(const slang::ast::Expression& expr, AckEnvironment& env) {
    using namespace slang::ast;
    if (!env.budget || !expr.type->isIntegral() || expr.type->getBitWidth() != 1)
        return std::nullopt;
    --env.budget;
    auto bit = [](const slang::SVInt& value) -> std::optional<bool> {
        return value.hasUnknown() ? std::nullopt : std::optional<bool>{bool(value != slang::SVInt(0))};
    };
    if (const auto* constant = expr.getConstant(); constant && constant->isInteger())
        return bit(constant->integer());
    if (const auto* integer = expr.as_if<IntegerLiteral>())
        return bit(integer->getValue());
    if (const auto* integer = expr.as_if<UnbasedUnsizedIntegerLiteral>())
        return bit(integer->getValue());
    auto eval = [&](const Expression& subexpr) { return evaluateAck(subexpr, env); };
    if (const auto* signal = directBit(expr)) {
        if (signal == &env.request)
            return env.requestHigh;
        if (signal == env.releasedReset)
            return true;
        if (const auto* driver = env.drivers.findContinuousDriver(*signal))
            return eval(*driver);
        if (env.releasedReset && env.drivers.isFreeInput(*signal)) {
            const auto input = std::find(env.inputs.begin(), env.inputs.end(), signal);
            if (input != env.inputs.end() && env.values)
                return bool(*env.values & (1u << (input - env.inputs.begin())));
            if (input == env.inputs.end() && !env.values && env.inputs.size() <= AckEnvironment::maxInputs)
                env.inputs.push_back(signal);
        }
    }
    if (const auto* conversion = expr.as_if<ConversionExpression>())
        return eval(conversion->operand());
    if (const auto* unary = expr.as_if<UnaryExpression>()) {
        if (unary->op == UnaryOperator::LogicalNot || unary->op == UnaryOperator::BitwiseNot) {
            if (const auto value = eval(unary->operand()))
                return !*value;
        }
    } else if (const auto* binary = expr.as_if<BinaryExpression>()) {
        if (binary->left().type->getBitWidth() != 1 || binary->right().type->getBitWidth() != 1)
            return std::nullopt;
        const auto left = eval(binary->left());
        const auto right = eval(binary->right());
        switch (binary->op) {
        case BinaryOperator::BinaryAnd:
        case BinaryOperator::LogicalAnd:
            if (left == false || right == false)
                return false;
            if (left == true && right == true)
                return true;
            break;
        case BinaryOperator::BinaryOr:
        case BinaryOperator::LogicalOr:
            if (left == true || right == true)
                return true;
            if (left == false && right == false)
                return false;
            break;
        default:
            break;
        }
    } else if (const auto* select = expr.as_if<ConditionalExpression>();
               select && select->conditions.size() == 1 && !select->conditions.front().pattern) {
        if (const auto condition = eval(*select->conditions.front().expr))
            return eval(*condition ? select->left() : select->right());
        const auto onTrue = eval(select->left());
        const auto onFalse = eval(select->right());
        if (onTrue == onFalse)
            return onTrue;
    }
    return std::nullopt;
}

std::optional<std::string> explainInvalidAck(const slang::ast::Expression& ack, const slang::ast::Expression& dstReset,
                                             const slang::ast::ValueSymbol& request, ReqAckDrivers& drivers) {
    AckEnvironment env{request, drivers};
    auto evaluate = [&](bool high) {
        env.requestHigh = high;
        env.budget = 256;
        return evaluateAck(ack, env);
    };
    if (const auto low = evaluate(false)) {
        if (*low)
            return "The destination ACK expression is high when the destination request is low.";
        return std::nullopt;
    }

    env.releasedReset = directBit(dstReset.unwrapImplicitConversions());
    if (!env.releasedReset || !drivers.isFreeInput(*env.releasedReset))
        return std::nullopt;
    evaluate(false);
    if (evaluate(true) == true || env.inputs.empty() || env.inputs.size() > AckEnvironment::maxInputs)
        return std::nullopt;
    for (unsigned mask = 0; mask < (1u << env.inputs.size()); ++mask) {
        env.values = mask;
        if (evaluate(false) != true || evaluate(true) != false)
            continue;
        std::string witness;
        for (size_t i = 0; i < env.inputs.size(); ++i) {
            if (i)
                witness += ", ";
            witness += env.inputs[i]->getHierarchicalPath() + ((mask & (1u << i)) ? "=1" : "=0");
        }
        return "With reset released and " + witness + ", ACK is high for a low request and low for a high request.";
    }
    return std::nullopt;
}

void appendReqAckCallerFindings(const slang::ast::InstanceSymbol& child, const std::string& path,
                                sv_cdccheck::ClockDomain* src, sv_cdccheck::ClockDomain* dst,
                                const RegisterByPath& registers, ReqAckDrivers& drivers,
                                std::vector<sv_cdccheck::CrossingReport>& crossings, int& sequence) {
    using namespace slang::ast;
    using namespace sv_cdccheck;
    using Direction = ArgumentDirection;
    const auto* req = connectedPort(child, "src_req_i", Direction::In);
    const auto* remoteReq = connectedPort(child, "dst_req_o", Direction::Out);
    const auto* remoteAck = connectedPort(child, "dst_ack_i", Direction::In);
    const auto* dstReset = connectedPort(child, "rst_dst_ni", Direction::In);
    if (!req || !remoteReq || !remoteAck || !connectedPort(child, "src_ack_o", Direction::Out) ||
        !connectedPort(child, "clk_src_i", Direction::In) || !connectedPort(child, "clk_dst_i", Direction::In) ||
        !connectedPort(child, "rst_src_ni", Direction::In) || !dstReset)
        return;

    auto append = [&](std::string signal, ClockDomain* from, const char* port, const char* rule, std::string rationale,
                      const char* recommendation) {
        CrossingReport report;
        report.id = "CAUTION-REQACK-" + std::to_string(++sequence);
        report.category = ViolationCategory::Caution;
        report.severity = Severity::Medium;
        report.source_signal = std::move(signal);
        report.dest_signal = path + "." + port;
        report.source_domain = from;
        report.dest_domain = dst;
        report.sync_type = SyncType::Handshake;
        report.relationship = from == dst ? "same_source" : "asynchronous";
        report.rule = rule;
        report.rationale = std::move(rationale);
        report.recommendation = recommendation;
        crossings.push_back(std::move(report));
    };

    const auto* output = remoteReq->as_if<AssignmentExpression>();
    const auto* destinationRequest = directBit(output && output->isLValueArg() ? output->left() : *remoteReq);
    if (destinationRequest) {
        if (auto rationale = explainInvalidAck(*remoteAck, *dstReset, *destinationRequest, drivers))
            append(destinationRequest->getHierarchicalPath(), dst, "dst_ack_i", "Ac_handshake_ack_without_req",
                   std::move(*rationale),
                   "Assert the destination acknowledgment only when the destination request is asserted.");
    }

    const auto* requestReg = drivers.sourceRegister(directBit(req->unwrapImplicitConversions()), 1, registers);
    if (!requestReg || !requestReg->domain || !requestReg->domain->isSameDomain(*src))
        return;
    if ((requestReg->self_clearing || requestReg->free_running_update) && parameterValue(child, "EnReqStabA") == 1) {
        append(requestReg->hier_path, src, "src_req_i", "Ac_handshake01",
               "Once asserted, the request register clears on the next source clock edge independently of ACK.",
               "Hold the request asserted until the source-side acknowledgment arrives.");
    }
    if (child.getDefinition().name != "prim_sync_reqack_data")
        return;
    const auto contract = reqAckDataContract(child, path);
    if (!contract || !contract->src_to_dst)
        return;
    const auto* data = connectedPort(child, "data_i", Direction::In, contract->width);
    const auto* dataReg =
        data ? drivers.sourceRegister(directValue(data->unwrapImplicitConversions()), contract->width, registers)
             : nullptr;
    if (dataReg && dataReg->domain && dataReg->domain->isSameDomain(*src) && dataReg->width == contract->width &&
        dataReg->free_running_update) {
        append(dataReg->hier_path, src, "data_i", "Ac_handshake02",
               "The unbuffered payload register changes on every non-reset source edge, including while "
               "a request is waiting for ACK.",
               "Hold the payload stable until the source-side request is acknowledged.");
    }
}

void annotateReqAckHoldContract(const slang::ast::InstanceSymbol& child, const std::string& path,
                                const sv_cdccheck::ClockDomain* src, const sv_cdccheck::ClockDomain* dst,
                                std::vector<sv_cdccheck::CrossingReport>& crossings) {
    using Direction = slang::ast::ArgumentDirection;
    if (parameterValue(child, "EnReqStabA") != 1 || !connectedPort(child, "clk_src_i", Direction::In) ||
        !connectedPort(child, "rst_src_ni", Direction::In) || !connectedPort(child, "src_req_i", Direction::In) ||
        !connectedPort(child, "src_ack_o", Direction::Out))
        return;

    const auto source = path + ".src_req_q";
    const auto destPrefix = path + ".req_sync.u_sync_1.";
    for (auto& crossing : crossings) {
        if (crossing.sync_type == sv_cdccheck::SyncType::Handshake && crossing.source_domain == src &&
            crossing.dest_domain == dst && crossing.source_signal == source &&
            crossing.dest_signal.starts_with(destPrefix))
            crossing.reqack_hold_enabled = true;
    }
}

void appendNamedReqackReviews(const slang::ast::Scope& scope, const std::string& parentPath,
                              const sv_cdccheck::ClockDatabase& clocks, const RegisterByPath& registers,
                              ReqAckDrivers& drivers, std::vector<sv_cdccheck::CrossingReport>& crossings,
                              int& sequence) {
    for (const auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            const auto& child = member.as<slang::ast::InstanceSymbol>();
            const std::string path = parentPath + "." + std::string(child.name);
            const auto name = child.getDefinition().name;
            if (name == "prim_sync_reqack" || name == "prim_sync_reqack_data") {
                auto* src = clocks.domainForSignal(path + ".clk_src_i");
                auto* dst = clocks.domainForSignal(path + ".clk_dst_i");
                if (src && dst && clocks.isAsynchronous(src, dst)) {
                    if (name == "prim_sync_reqack")
                        annotateReqAckHoldContract(child, path, src, dst, crossings);
                    appendReqAckCallerFindings(child, path, src, dst, registers, drivers, crossings, sequence);
                }
            }
            if (name == "prim_sync_reqack_data") {
                std::unordered_set<std::string> ports;
                std::unordered_set<std::string> connectedPorts;
                for (const auto* connection : child.getPortConnections()) {
                    if (connection) {
                        ports.insert(std::string(connection->port.name));
                        const auto* expression = connection->getExpression();
                        if (expression && expression->kind != slang::ast::ExpressionKind::EmptyArgument)
                            connectedPorts.insert(std::string(connection->port.name));
                    }
                }
                const bool signature = ports.contains("clk_src_i") && ports.contains("clk_dst_i") &&
                                       ports.contains("src_req_i") && ports.contains("src_ack_o") &&
                                       ports.contains("dst_req_o") && ports.contains("dst_ack_i");
                auto* srcDomain = clocks.domainForSignal(path + ".clk_src_i");
                auto* dstDomain = clocks.domainForSignal(path + ".clk_dst_i");
                if (signature && srcDomain && dstDomain && !srcDomain->isSameDomain(*dstDomain)) {
                    const auto dataContract = reqAckDataContract(child, path);
                    auto append = [&](sv_cdccheck::ClockDomain* from, sv_cdccheck::ClockDomain* to,
                                      const char* sourcePort, const char* destPort) {
                        sv_cdccheck::CrossingReport report;
                        report.id = "CAUTION-REQACK-" + std::to_string(++sequence);
                        report.category = sv_cdccheck::ViolationCategory::Caution;
                        report.severity = sv_cdccheck::Severity::Medium;
                        report.source_signal = path + "." + sourcePort;
                        report.dest_signal = path + "." + destPort;
                        report.source_domain = from;
                        report.dest_domain = to;
                        report.sync_type = sv_cdccheck::SyncType::Handshake;
                        report.rule = "Ac_cdc01";
                        report.recommendation =
                            "Review named prim_sync_reqack_data clock boundary; "
                            "port signature is recognized but internal synchronization is not verified";
                        report.rationale = "A two-clock req/ack primitive has source and destination "
                                           "clock ports in different domains; this is an integration review item.";
                        if (dataContract &&
                            ((dataContract->src_to_dst && std::string_view(sourcePort) == "src_req_i") ||
                             (!dataContract->src_to_dst && std::string_view(sourcePort) == "dst_ack_i")))
                            report.reqack_data_contract = *dataContract;
                        crossings.push_back(std::move(report));
                    };
                    if (connectedPorts.contains("src_req_i") && connectedPorts.contains("dst_req_o"))
                        append(srcDomain, dstDomain, "src_req_i", "dst_req_o");
                    if (connectedPorts.contains("dst_ack_i") && connectedPorts.contains("src_ack_o"))
                        append(dstDomain, srcDomain, "dst_ack_i", "src_ack_o");
                }
            }
            appendNamedReqackReviews(child.body, path, clocks, registers, drivers, crossings, sequence);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
            if (!block.isUninstantiated)
                appendNamedReqackReviews(block, parentPath + "." + block.getExternalName(), clocks, registers, drivers,
                                         crossings, sequence);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (const auto* entry : array.entries)
                if (entry && !entry->isUninstantiated)
                    appendNamedReqackReviews(*entry, entry->getHierarchicalPath(), clocks, registers, drivers,
                                             crossings, sequence);
        }
    }
}

const slang::ast::ValueSymbol* fifoSignal(const slang::ast::Expression& expr) {
    const auto* named = expr.unwrapImplicitConversions().as_if<slang::ast::NamedValueExpression>();
    return named ? &named->symbol : nullptr;
}

const slang::ast::Statement& fifoSingleStatement(const slang::ast::Statement& stmt) {
    using namespace slang::ast;
    if (const auto* block = stmt.as_if<BlockStatement>(); block && block->blockKind == StatementBlockKind::Sequential)
        return fifoSingleStatement(block->body);
    if (const auto* list = stmt.as_if<StatementList>(); list && list->list.size() == 1)
        return fifoSingleStatement(*list->list.front());
    return stmt;
}

const slang::ast::Expression* fifoCondition(const slang::ast::ConditionalStatement& stmt) {
    if (stmt.conditions.size() != 1 || stmt.conditions.front().pattern)
        return nullptr;
    return &stmt.conditions.front().expr->unwrapImplicitConversions();
}

const slang::ast::AssignmentExpression* fifoNonblockingAssignment(const slang::ast::Statement& stmt) {
    using namespace slang::ast;
    const auto* expr = fifoSingleStatement(stmt).as_if<ExpressionStatement>();
    const auto* assign = expr ? expr->expr.as_if<AssignmentExpression>() : nullptr;
    if (!assign || !assign->isNonBlocking() || assign->isCompound() || assign->timingControl)
        return nullptr;
    return assign;
}

std::optional<slang::SVInt> fifoResetValue(const slang::ast::Statement& branch,
                                           const slang::ast::VariableSymbol& pointer,
                                           slang::ast::EvalContext& context) {
    using namespace slang::ast;
    const auto& stmt = fifoSingleStatement(branch);
    const auto* list = stmt.as_if<StatementList>();
    const Statement* single = &stmt;
    const auto writes = list ? list->list : std::span<const Statement* const>{&single, 1};
    const Expression* value = nullptr;
    for (const auto* write : writes) {
        const auto* assign = fifoNonblockingAssignment(*write);
        const auto* target = assign ? fifoSignal(assign->left()) : nullptr;
        if (!target)
            return std::nullopt;
        if (target != &pointer)
            continue;
        if (value)
            return std::nullopt;
        value = &assign->right();
    }
    const auto initial = value ? value->eval(context) : slang::ConstantValue{};
    if (!initial.isInteger() || initial.hasUnknown())
        return std::nullopt;
    return initial.integer();
}

bool fifoTogglesPointer(const slang::ast::Statement& stmt, const slang::ast::VariableSymbol& pointer,
                        slang::ast::EvalContext& context) {
    using namespace slang::ast;
    const auto* update = fifoNonblockingAssignment(stmt);
    if (!update || fifoSignal(update->left()) != &pointer)
        return false;
    const auto* toggle = update->right().unwrapImplicitConversions().as_if<BinaryExpression>();
    if (!toggle || toggle->op != BinaryOperator::BinaryXor)
        return false;
    const Expression* mask = nullptr;
    if (fifoSignal(toggle->left()) == &pointer)
        mask = &toggle->right();
    else if (fifoSignal(toggle->right()) == &pointer)
        mask = &toggle->left();
    if (!mask)
        return false;
    const auto value = mask->eval(context);
    return value.isInteger() && !value.hasUnknown() &&
           bool(value.integer().resize(pointer.getType().getBitWidth()) != slang::SVInt(0));
}

constexpr unsigned kFifoValidOnly = 1;
constexpr unsigned kFifoReadyOnly = 2;
constexpr unsigned kFifoBothLow = 4;
constexpr unsigned kFifoBlocked = kFifoValidOnly | kFifoReadyOnly | kFifoBothLow;

// Which blocked valid/ready valuations can take the true arm of a direct gate?
std::optional<unsigned> fifoTrueWhenBlocked(const slang::ast::Expression* condition, const slang::ast::Symbol* valid,
                                            const slang::ast::Symbol* ready) {
    using namespace slang::ast;
    if (!condition)
        return std::nullopt;
    const auto* signal = fifoSignal(*condition);
    if (signal == valid)
        return kFifoValidOnly;
    if (signal == ready)
        return kFifoReadyOnly;
    const auto* gate = condition->unwrapImplicitConversions().as_if<BinaryExpression>();
    if (!gate || (gate->op != BinaryOperator::LogicalAnd && gate->op != BinaryOperator::BinaryAnd))
        return std::nullopt;
    const auto* left = fifoSignal(gate->left());
    const auto* right = fifoSignal(gate->right());
    if ((left == valid && right == ready) || (left == ready && right == valid))
        return 0;
    return std::nullopt;
}

const slang::ast::Expression* fifoContinuousValue(const slang::ast::InstanceSymbol& fifo,
                                                  const slang::ast::ValueSymbol& signal, uint64_t width) {
    using namespace slang::ast;
    // Local variables with a whole-value continuous assignment have a single driver in legal RTL.
    if (!signal.as_if<VariableSymbol>() || signal.getParentScope() != &fifo.body || !signal.getType().isIntegral() ||
        signal.getType().getBitWidth() != width)
        return nullptr;
    const Expression* value = nullptr;
    for (const auto& member : fifo.body.members()) {
        const auto* continuous = member.as_if<ContinuousAssignSymbol>();
        const auto* assign = continuous ? continuous->getAssignment().as_if<AssignmentExpression>() : nullptr;
        if (!assign || fifoSignal(assign->left()) != &signal)
            continue;
        if (value || continuous->getDelay())
            return nullptr;
        value = &assign->right();
    }
    return value;
}

bool fifoIsGrayEncoding(const slang::ast::Expression& value, const slang::ast::ValueSymbol& next, uint64_t width,
                        slang::ast::EvalContext& context) {
    using namespace slang::ast;
    const auto* gray = value.unwrapImplicitConversions().as_if<BinaryExpression>();
    if (!gray || gray->op != BinaryOperator::BinaryXor || gray->type->getBitWidth() != width)
        return false;
    const bool nextOnLeft = fifoSignal(gray->left()) == &next;
    if (!nextOnLeft && fifoSignal(gray->right()) != &next)
        return false;
    const auto& shifted = nextOnLeft ? gray->right() : gray->left();
    const auto* shift = shifted.unwrapImplicitConversions().as_if<BinaryExpression>();
    if (!shift || shift->op != BinaryOperator::LogicalShiftRight || shift->type->getBitWidth() != width ||
        fifoSignal(shift->left()) != &next)
        return false;
    const auto amount = shift->right().eval(context);
    return amount.isInteger() && !amount.hasUnknown() && bool(amount.integer() == slang::SVInt(1));
}

bool fifoAdvancesBinaryPointer(const slang::ast::InstanceSymbol& fifo, const slang::ast::Statement& branch,
                               const slang::ast::Statement& reset, const slang::ast::VariableSymbol& pointer,
                               const slang::SVInt& grayReset, const slang::ast::Symbol* valid,
                               const slang::ast::Symbol* ready, unsigned blocked, slang::ast::EvalContext& context) {
    using namespace slang::ast;
    // Require the binary state and its Gray encoding to capture the same next value on this edge.
    const auto* list = fifoSingleStatement(branch).as_if<StatementList>();
    if (!list || list->list.size() != 2)
        return false;
    const auto* grayWrite = fifoNonblockingAssignment(*list->list[0]);
    const auto* binaryWrite = fifoNonblockingAssignment(*list->list[1]);
    if (!grayWrite || !binaryWrite)
        return false;
    if (fifoSignal(binaryWrite->left()) == &pointer)
        std::swap(grayWrite, binaryWrite);
    const auto* binaryTarget = fifoSignal(binaryWrite->left());
    const auto* binary = binaryTarget ? binaryTarget->as_if<VariableSymbol>() : nullptr;
    const auto width = pointer.getType().getBitWidth();
    if (fifoSignal(grayWrite->left()) != &pointer || !binary || binary == &pointer ||
        binary->getParentScope() != &fifo.body || !binary->getType().isIntegral() ||
        binary->getType().getBitWidth() != width)
        return false;

    const auto* next = fifoSignal(binaryWrite->right());
    const auto* nextValue = next ? fifoContinuousValue(fifo, *next, width) : nullptr;
    if (!nextValue)
        return false;
    const auto* grayValue = &grayWrite->right();
    if (const auto* grayNext = fifoSignal(*grayValue))
        grayValue = fifoContinuousValue(fifo, *grayNext, width);
    if (!grayValue || !fifoIsGrayEncoding(*grayValue, *next, width, context))
        return false;

    if (const auto* select = nextValue->unwrapImplicitConversions().as_if<ConditionalExpression>()) {
        if (select->conditions.size() != 1 || select->conditions.front().pattern ||
            fifoSignal(select->right()) != binary)
            return false;
        const auto enabled = fifoTrueWhenBlocked(select->conditions.front().expr, valid, ready);
        if (!enabled || !(blocked & *enabled))
            return false;
        nextValue = &select->left();
    }

    const auto* add = nextValue->unwrapImplicitConversions().as_if<BinaryExpression>();
    if (!add || add->op != BinaryOperator::Add || add->type->getBitWidth() < width)
        return false;
    const Expression* step = nullptr;
    if (fifoSignal(add->left()) == binary)
        step = &add->right();
    else if (fifoSignal(add->right()) == binary)
        step = &add->left();
    if (!step)
        return false;
    const auto increment = step->eval(context);
    // Slang can size an addition from the constant operand. Compare modulo the stored width.
    if (!increment.isInteger() || increment.hasUnknown() || bool(increment.integer().resize(width) == slang::SVInt(0)))
        return false;

    const auto binaryReset = fifoResetValue(reset, *binary, context);
    return binaryReset && bool((*binaryReset ^ binaryReset->lshr(1u)) == grayReset);
}

enum class FifoBlockedUpdate { None, GrayXor, BinaryAdvance };

FifoBlockedUpdate fifoUpdatesWhileBlocked(const slang::ast::InstanceSymbol& fifo,
                                          const slang::ast::VariableSymbol& pointer, const slang::ast::Symbol* clock,
                                          const slang::ast::Symbol* reset, const slang::ast::Symbol* valid,
                                          const slang::ast::Symbol* ready) {
    using namespace slang::ast;
    if (!clock || !reset || !valid || !ready || valid == ready)
        return FifoBlockedUpdate::None;
    for (const auto& member : fifo.body.members()) {
        const auto* block = member.as_if<ProceduralBlockSymbol>();
        if (!block || block->procedureKind != ProceduralBlockKind::AlwaysFF)
            continue;
        const auto* timed = block->getBody().as_if<TimedStatement>();
        const auto* events = timed ? timed->timing.as_if<EventListControl>() : nullptr;
        if (!events || events->events.size() != 2)
            continue;
        auto hasEvent = [&](EdgeKind edge, const Symbol* signal) {
            return std::any_of(events->events.begin(), events->events.end(), [&](const TimingControl* item) {
                const auto* event = item->as_if<SignalEventControl>();
                return event && !event->iffCondition && event->edge == edge && fifoSignal(event->expr) == signal;
            });
        };
        if (!hasEvent(EdgeKind::PosEdge, clock) || !hasEvent(EdgeKind::NegEdge, reset))
            continue;

        const auto* resetIf = fifoSingleStatement(timed->stmt).as_if<ConditionalStatement>();
        const auto* resetTest = resetIf ? fifoCondition(*resetIf) : nullptr;
        const auto* inverted = resetTest ? resetTest->as_if<UnaryExpression>() : nullptr;
        if (!resetIf || !resetIf->ifFalse || !inverted || inverted->op != UnaryOperator::LogicalNot ||
            fifoSignal(inverted->operand()) != reset)
            continue;

        EvalContext context(*block);
        const auto grayReset = fifoResetValue(resetIf->ifTrue, pointer, context);
        if (!grayReset)
            continue;
        const auto& active = fifoSingleStatement(*resetIf->ifFalse);
        if (fifoTogglesPointer(active, pointer, context))
            return FifoBlockedUpdate::GrayXor;
        auto advances = [&](const Statement& arm, unsigned blocked) {
            return blocked && fifoAdvancesBinaryPointer(fifo, arm, resetIf->ifTrue, pointer, *grayReset, valid, ready,
                                                        blocked, context);
        };
        if (const auto* gate = active.as_if<ConditionalStatement>()) {
            const auto enabled = fifoTrueWhenBlocked(fifoCondition(*gate), valid, ready);
            if (!enabled)
                continue;
            if (*enabled == 0 && gate->ifFalse && fifoTogglesPointer(*gate->ifFalse, pointer, context))
                return FifoBlockedUpdate::GrayXor;
            if (advances(gate->ifTrue, *enabled) ||
                (gate->ifFalse && advances(*gate->ifFalse, kFifoBlocked & ~*enabled)))
                return FifoBlockedUpdate::BinaryAdvance;
        } else if (advances(active, kFifoBlocked)) {
            return FifoBlockedUpdate::BinaryAdvance;
        }
    }
    return FifoBlockedUpdate::None;
}

void annotateFifoTransferContracts(const slang::ast::Scope& scope, const std::string& parentPath,
                                   const sv_cdccheck::ClockDatabase& clocks,
                                   std::vector<sv_cdccheck::CrossingReport>& crossings, int& sequence) {
    using namespace slang::ast;
    using namespace sv_cdccheck;
    using Direction = ArgumentDirection;
    for (const auto& member : scope.members()) {
        if (const auto* instance = member.as_if<InstanceSymbol>()) {
            const auto& child = *instance;
            const std::string path = parentPath + "." + std::string(child.name);
            if (child.getDefinition().name == "prim_fifo_async") {
                auto annotateSide = [&](bool write) {
                    const auto* clock = write ? "clk_wr_i" : "clk_rd_i";
                    const auto* otherClock = write ? "clk_rd_i" : "clk_wr_i";
                    const auto* reset = write ? "rst_wr_ni" : "rst_rd_ni";
                    const auto* valid = write ? "wvalid_i" : "rvalid_o";
                    const auto* ready = write ? "wready_o" : "rready_i";
                    const auto* name = write ? "fifo_wptr_gray_q" : "fifo_rptr_gray_q";
                    if (!connectedPort(child, clock, Direction::In) || !connectedPort(child, reset, Direction::In) ||
                        !connectedPort(child, valid, write ? Direction::In : Direction::Out) ||
                        !connectedPort(child, ready, write ? Direction::Out : Direction::In))
                        return;

                    const auto source = path + "." + name;
                    const auto sync = path + (write ? ".sync_wptr." : ".sync_rptr.");
                    auto* src = clocks.domainForSignal(path + "." + clock);
                    auto* dst = clocks.domainForSignal(path + "." + otherClock);
                    const CrossingReport* verified = nullptr;
                    for (auto& crossing : crossings) {
                        if (crossing.source_signal != source)
                            continue;
                        crossing.fifo_transfer_contract = FifoTransferContract{path, write};
                        if (!verified && crossing.source_domain == src && crossing.dest_domain == dst &&
                            crossing.dest_signal.starts_with(sync) &&
                            (crossing.sync_type == SyncType::TwoFF || crossing.sync_type == SyncType::ThreeFF))
                            verified = &crossing;
                    }
                    if (!verified || !src || !dst || !clocks.isAsynchronous(src, dst))
                        return;
                    const auto* symbol = child.body.find(name);
                    const auto* pointer = symbol ? symbol->as_if<VariableSymbol>() : nullptr;
                    if (!pointer || !pointer->getType().isIntegral() || pointer->getType().getBitWidth() < 2)
                        return;
                    auto portSignal = [&](std::string_view port) {
                        return child.body.findPort(port)->as<PortSymbol>().internalSymbol;
                    };
                    const auto blockedUpdate = fifoUpdatesWhileBlocked(
                        child, *pointer, portSignal(clock), portSignal(reset), portSignal(valid), portSignal(ready));
                    if (blockedUpdate == FifoBlockedUpdate::None)
                        return;

                    CrossingReport finding;
                    finding.id = "CAUTION-FIFO-" + std::to_string(++sequence);
                    finding.category = ViolationCategory::Caution;
                    finding.severity = Severity::Medium;
                    finding.source_signal = source;
                    finding.dest_signal = verified->dest_signal;
                    finding.source_domain = src;
                    finding.dest_domain = dst;
                    finding.relationship = "asynchronous";
                    finding.rule = "Ac_fifo01";
                    finding.rationale =
                        std::string(write ? "Write" : "Read") +
                        (blockedUpdate == FifoBlockedUpdate::GrayXor
                             ? " Gray pointer has a nonzero XOR update outside reset even when valid or ready is low."
                             : " Gray pointer captures the encoding of a nonzero binary pointer advance outside "
                               "reset even when valid or ready is low.");
                    finding.recommendation = "Hold the Gray pointer stable unless both local valid and ready are high.";
                    crossings.push_back(std::move(finding));
                };
                annotateSide(true);
                annotateSide(false);
            }
            annotateFifoTransferContracts(child.body, path, clocks, crossings, sequence);
        } else if (const auto* block = member.as_if<GenerateBlockSymbol>()) {
            if (!block->isUninstantiated)
                annotateFifoTransferContracts(*block, parentPath + "." + block->getExternalName(), clocks, crossings,
                                              sequence);
        } else if (const auto* array = member.as_if<GenerateBlockArraySymbol>()) {
            for (const auto* entry : array->entries)
                if (entry && !entry->isUninstantiated)
                    annotateFifoTransferContracts(*entry, entry->getHierarchicalPath(), clocks, crossings, sequence);
        }
    }
}

// Load a CDC YAML config: top-level `sync_cells: [...]` and
// `glitch_free_mux_cells: [...]` lists. Missing keys are tolerated.
// Errors are reported once and otherwise ignored so a bad config does
// not block the run.
void loadCdcConfigFile(const std::string& path,
                      std::unordered_set<std::string>& mux_out,
                      std::unordered_set<std::string>& sync_out)
{
    if (path.empty()) return;
    try {
        YAML::Node root = YAML::LoadFile(path);
        if (root["glitch_free_mux_cells"]) {
            for (const auto& v : root["glitch_free_mux_cells"])
                mux_out.insert(v.as<std::string>());
        }
        if (root["sync_cells"]) {
            for (const auto& v : root["sync_cells"])
                sync_out.insert(v.as<std::string>());
        }
    } catch (const std::exception& ex) {
        std::cerr << "svlens cdc: warning: could not parse --cdc-config: "
                  << ex.what() << "\n";
    }
}

} // namespace

sv_cdccheck::AnalysisResult analyzeCdcCompilation(slang::ast::Compilation& compilation,
                                                  const CdcCliOptions& opts) {
    compilation.getRoot();
    compilation.getAllDiagnostics();

    if (!opts.quiet)
        std::cout << "svlens cdc: Design elaborated successfully.\n";

    sv_cdccheck::ClockDatabase clockDb;
    sv_cdccheck::ClockTreeAnalyzer clockAnalyzer(compilation, clockDb);

    // Build the safe-cell registry: built-in defaults ∪ --sync-cell /
    // --glitch-free-mux-cell flags ∪ contents of --cdc-config YAML.
    {
        std::unordered_set<std::string> safe_mux = defaultSafeMuxCells();
        std::unordered_set<std::string> safe_sync = defaultSafeSyncCells();
        for (auto& n : opts.userGlitchFreeMuxCells) safe_mux.insert(n);
        for (auto& n : opts.userSyncCells) safe_sync.insert(n);
        loadCdcConfigFile(opts.cdcConfigFile, safe_mux, safe_sync);
        clockAnalyzer.setSafeMuxCells(safe_mux);
        clockAnalyzer.setSafeSyncCells(safe_sync);
        if (opts.verbose) {
            std::cout << "  Safe glitch-free mux cells: " << safe_mux.size() << "\n";
            std::cout << "  Safe sync cells: " << safe_sync.size() << "\n";
        }
    }

    std::vector<sv_cdccheck::SdcFalsePath> sdcFalsePaths;
    std::vector<sv_cdccheck::SdcMaxDelay> sdcMaxDelays;
    bool ackInputWitnesses = true;
    if (!opts.sdcFile.empty()) {
        if (opts.verbose)
            std::cout << "  Loading SDC: " << opts.sdcFile << "\n";
        auto sdc = sv_cdccheck::SdcParser::parse(opts.sdcFile);
        ackInputWitnesses = sdc.case_analysis.empty() && !sdc.skipped_case_analysis;
        if (sdc.skipped_clock_groups)
            std::cerr << "svlens cdc: warning: skipped " << sdc.skipped_clock_groups
                      << " unsupported set_clock_groups command(s); CDC relationships may be incomplete\n";
        if (sdc.skipped_case_analysis)
            std::cerr << "svlens cdc: warning: skipped " << sdc.skipped_case_analysis
                      << " unsupported or invalid set_case_analysis command(s)\n";
        if (sdc.skipped_max_delays)
            std::cerr << "svlens cdc: warning: skipped " << sdc.skipped_max_delays
                      << " unsupported or invalid set_max_delay command(s); timing context may be incomplete\n";
        sdcFalsePaths = sdc.false_paths;
        sdcMaxDelays = sdc.max_delays;
        clockAnalyzer.loadSdc(sdc);
    }

    sv_cdccheck::ClockYamlParser clockYamlParser;
    if (!opts.clockYamlFile.empty()) {
        if (opts.verbose)
            std::cout << "  Loading clock YAML: " << opts.clockYamlFile << "\n";
        if (!clockYamlParser.loadFile(opts.clockYamlFile)) {
            std::cerr << "svlens cdc: warning: could not load clock YAML file: "
                      << opts.clockYamlFile << "\n";
        } else {
            clockYamlParser.applyTo(clockDb);
            if (opts.verbose)
                std::cout << "  Clock sources from YAML: "
                          << clockYamlParser.getConfig().clock_sources.size() << "\n";
        }
    }

    clockAnalyzer.analyze();
    for (const auto& warning : clockAnalyzer.caseAnalysisWarnings())
        std::cerr << "svlens cdc: warning: set_case_analysis: " << warning << "\n";
    if (clockAnalyzer.skippedSdcRelationshipGroups())
        std::cerr << "svlens cdc: warning: skipped " << clockAnalyzer.skippedSdcRelationshipGroups()
                  << " SDC clock relationship group(s) with unresolved, ambiguous, or overlapping clocks\n";
    if (opts.checkClockMux)
        clockAnalyzer.detectUnsafeCombClocks();

    if (opts.verbose) {
        std::cout << "  Clock sources: " << clockDb.sources.size() << "\n";
        for (const auto& src : clockDb.sources)
            std::cout << "    " << src->name << " (" << src->origin_signal << ")\n";
    }

    auto classifier = std::make_unique<sv_cdccheck::FFClassifier>(compilation, clockDb);
    classifier->analyze();

    if (!opts.quiet)
        std::cout << "  FFs detected: " << classifier->getFFNodes().size() << "\n";

    for (const auto& err : classifier->getErrors())
        std::cerr << "svlens cdc: error: " << err.hier_path << ": " << err.message << "\n";

    sv_cdccheck::ConnectivityBuilder connectivity(compilation, classifier->getFFNodes());
    connectivity.analyze();

    if (opts.verbose)
        std::cout << "  FF-to-FF edges: " << connectivity.getEdges().size() << "\n";

    sv_cdccheck::CrossingDetector detector(connectivity.getEdges(), clockDb);
    if (!sdcFalsePaths.empty())
        detector.setFalsePaths(sdcFalsePaths);
    if (!sdcMaxDelays.empty())
        detector.setMaxDelays(sdcMaxDelays);
    detector.analyze();
    auto crossings = detector.getCrossings();

    // Emit Ac_cdc05 violations for any flop using a comb-driven (unsafe)
    // clock. Each flop in such a domain gets a structural violation
    // independent of any FF-to-FF crossing. The corresponding clock
    // source has already been marked by detectUnsafeCombClocks() above.
    if (opts.checkClockMux) {
        int ac05_counter = 0;
        for (const auto& ff : classifier->getFFNodes()) {
            if (!ff || !ff->domain || !ff->domain->source) continue;
            if (!ff->domain->source->is_unsafe_comb_clock) continue;
            sv_cdccheck::CrossingReport r;
            r.id = "VIOLATION-CLKMUX-" + std::to_string(++ac05_counter);
            r.category = sv_cdccheck::ViolationCategory::Violation;
            r.severity = sv_cdccheck::Severity::High;
            r.source_signal = ff->domain->source->origin_signal;
            r.dest_signal = ff->hier_path;
            r.dest_domain = ff->domain;
            r.sync_type = sv_cdccheck::SyncType::None;
            r.rule = "Ac_cdc05";
            r.recommendation = "[Ac_cdc05] Flop clock is driven by a "
                "combinational expression. Use a glitch-free clock mux "
                "primitive (e.g. BUFGCTRL / ICG_MUX / prim_clock_mux2) "
                "or declare the mux output as an SDC generated clock. "
                "User-configurable safe-cell list: --glitch-free-mux-cell "
                "<name> or --cdc-config <yaml>.";
            crossings.push_back(std::move(r));
        }
    }

    sv_cdccheck::SyncVerifier verifier(crossings, classifier->getFFNodes(),
                                       connectivity.getEdges(), &clockDb);
    verifier.setRequiredStages(opts.syncStages);
    verifier.analyze();

    // Record the clock boundary of a named req/ack primitive even when its
    // internal FF graph is opaque to the generic crossing detector. A name
    // and port signature merit CAUTION, not a claim of safe synchronization.
    int reqackSequence = 0;
    int fifoSequence = 0;
    RegisterByPath registers;
    for (const auto& ff : classifier->getFFNodes()) {
        if (ff->declared_path.empty())
            continue;
        const auto [entry, inserted] = registers.try_emplace(ff->declared_path, ff.get());
        if (!inserted)
            entry->second = nullptr;
    }
    const auto& root = compilation.getRoot();
    for (const auto* top : root.topInstances) {
        if (top && top->name == opts.topModule) {
            ReqAckDrivers drivers(root, *top, clockDb, ackInputWitnesses);
            appendNamedReqackReviews(top->body, std::string(top->name), clockDb, registers, drivers, crossings,
                                     reqackSequence);
            annotateFifoTransferContracts(top->body, std::string(top->name), clockDb, crossings, fifoSequence);
        }
    }

    sv_cdccheck::WaiverManager waiverMgr;
    if (!opts.waiverFile.empty()) {
        if (opts.verbose)
            std::cout << "  Loading waivers: " << opts.waiverFile << "\n";
        if (!waiverMgr.loadFile(opts.waiverFile)) {
            std::cerr << "svlens cdc: warning: could not load waiver file: "
                      << opts.waiverFile << "\n";
        } else if (opts.verbose) {
            std::cout << "  Waivers loaded: " << waiverMgr.getWaivers().size() << "\n";
        }
    }

    svlens::InlineWaiver inlineWaiver;
    std::unordered_map<std::string, slang::SourceLocation> ffLocations;
    for (const auto& ff : classifier->getFFNodes())
        ffLocations.emplace(ff->hier_path, ff->location);
    for (auto& c : crossings) {
        bool waived = waiverMgr.isWaived(c.source_signal, c.dest_signal);
        if (!waived) {
            if (const auto it = ffLocations.find(c.dest_signal); it != ffLocations.end())
                waived =
                    inlineWaiver.matches(compilation.getSourceManager(), it->second, {c.rule}, c.dest_signal, true);
        }
        if (waived)
            c.category = sv_cdccheck::ViolationCategory::Waived;
    }

    if (opts.ignoreGated) {
        crossings.erase(std::remove_if(crossings.begin(), crossings.end(),
                        [](const sv_cdccheck::CrossingReport& c) {
                            return c.severity == sv_cdccheck::Severity::Low;
                        }),
                        crossings.end());
    }

    sv_cdccheck::AnalysisResult result;
    result.sourceManager = compilation.getSourceManager();
    result.clock_db = std::move(clockDb);
    result.crossings = std::move(crossings);
    result.ff_nodes = classifier->releaseFFNodes();
    result.edges = connectivity.getEdges();
    return result;
}

void emitCdcReports(const CdcCliOptions& opts,
                    const sv_cdccheck::AnalysisResult& result) {
    fs::create_directories(opts.outputDir);
    bool svaWritten = false;
    if (!opts.svaOutputFile.empty()) {
        sv_cdccheck::ReportGenerator svaReport(result);
        svaWritten = svaReport.generateSVA(opts.svaOutputFile, opts.topModule);
        if (!svaWritten) {
            std::cerr << "svlens cdc: warning: failed to write --emit-sva file '" << opts.svaOutputFile
                      << "' (parent directory missing or " << "permission denied); analysis result is unaffected.\n";
        }
    }
    sv_cdccheck::ReportGenerator report(result, svaWritten);

    if (opts.format == "md" || opts.format == "all")
        report.generateMarkdown(fs::path(opts.outputDir) / "cdc_report.md");
    if (opts.format == "json" || opts.format == "all")
        report.generateJSON(fs::path(opts.outputDir) / "cdc_report.json");
    if (opts.format == "html" || opts.format == "all")
        report.generateHTML(fs::path(opts.outputDir) / "cdc_report.html", opts.topModule);
    if (opts.format == "sdc" || opts.format == "all")
        report.generateSDC(fs::path(opts.outputDir) / "cdc_constraints.sdc");
    if (opts.format == "waiver" || opts.format == "all")
        report.generateWaiverTemplate(fs::path(opts.outputDir) / "cdc_waiver_template.yaml");
    if (!opts.dumpGraphFile.empty())
        report.generateDOT(opts.dumpGraphFile);
}

void printCdcSummary(const CdcCliOptions& opts,
                     const sv_cdccheck::AnalysisResult& result) {
    if (opts.quiet)
        return;

    std::cout << "\n  === CDC Summary ===\n";
    std::cout << "  VIOLATION:  " << result.violation_count() << "\n";
    std::cout << "  CAUTION:    " << result.caution_count() << "\n";
    std::cout << "  CONVENTION: " << result.convention_count() << "\n";
    std::cout << "  INFO:       " << result.info_count() << "\n";
    std::cout << "  WAIVED:     " << result.waived_count() << "\n";
    std::cout << "\n  Reports written to: " << opts.outputDir << "/\n";
}

} // namespace cdccli
