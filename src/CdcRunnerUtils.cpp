#include "CdcRunnerUtils.h"
#include "cdc/clock_rules.h"
#include "cdc/delivery.h"
#include "cdc/logic_paths.h"
#include "cdc/port_input_groups.h"
#include "cdc/reset_rules.h"
#include "cdc/setup_checks.h"
#include "CommonCli.h"
#include "InlineWaiver.h"

#include "sv-cdccheck/ast_utils.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/sdc_parser.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/crossing_detector.h"
#include "sv-cdccheck/sync_verifier.h"
#include "sv-cdccheck/report_generator.h"
#include "sv-cdccheck/waiver.h"
#include "sv-cdccheck/clock_yaml_parser.h"
#include "sv-cdccheck/declaration.h"

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/ParameterSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/types/Type.h>
#include <slang/ast/Expression.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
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

std::optional<sv_cdccheck::ReqAckDataContract>
reqAckDataContract(const slang::ast::InstanceSymbol& child, const std::string& path,
                   const std::unordered_set<std::string>& connectedPorts) {
    auto parameterValue = [&](std::string_view name) -> std::optional<uint64_t> {
        for (const auto* parameter : child.body.getParameters()) {
            if (!parameter || parameter->symbol.name != name ||
                parameter->symbol.kind != slang::ast::SymbolKind::Parameter)
                continue;
            const auto& value = parameter->symbol.as<slang::ast::ParameterSymbol>().getValue();
            if (!value.isInteger() || value.hasUnknown())
                return std::nullopt;
            return value.integer().as<uint64_t>();
        }
        return std::nullopt;
    };
    const auto width = parameterValue("Width");
    const auto direction = parameterValue("DataSrc2Dst");
    const auto dataReg = parameterValue("DataReg");
    const auto reqStability = parameterValue("EnReqStabA");
    if (!width || *width == 0 || *width > std::numeric_limits<uint32_t>::max() || !direction || *direction > 1 ||
        !dataReg || *dataReg != 0 || !reqStability || *reqStability > 1)
        return std::nullopt;

    auto hasPort = [&](std::string_view name, slang::ast::ArgumentDirection expected, uint64_t expectedWidth) {
        const auto* symbol = child.body.findPort(name);
        if (!symbol || symbol->kind != slang::ast::SymbolKind::Port || !connectedPorts.contains(std::string(name)))
            return false;
        const auto& port = symbol->as<slang::ast::PortSymbol>();
        return port.direction == expected && port.getType().isIntegral() &&
               port.getType().getBitWidth() == expectedWidth;
    };
    using Direction = slang::ast::ArgumentDirection;
    if (!hasPort("clk_src_i", Direction::In, 1) || !hasPort("rst_src_ni", Direction::In, 1) ||
        !hasPort("clk_dst_i", Direction::In, 1) || !hasPort("rst_dst_ni", Direction::In, 1) ||
        !hasPort("src_req_i", Direction::In, 1) || !hasPort("src_ack_o", Direction::Out, 1) ||
        !hasPort("dst_req_o", Direction::Out, 1) || !hasPort("dst_ack_i", Direction::In, 1) ||
        !hasPort("data_i", Direction::In, *width) || !hasPort("data_o", Direction::Out, *width))
        return std::nullopt;
    return sv_cdccheck::ReqAckDataContract{path, *direction == 1, static_cast<uint32_t>(*width)};
}

void appendNamedReqackReviews(const slang::ast::Scope& scope, const std::string& parentPath,
                              const sv_cdccheck::ClockDatabase& clocks,
                              std::vector<sv_cdccheck::CrossingReport>& crossings, int& sequence) {
    for (const auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            const auto& child = member.as<slang::ast::InstanceSymbol>();
            const std::string path = parentPath + "." + std::string(child.name);
            if (child.getDefinition().name == "prim_sync_reqack_data") {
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
                    const auto dataContract = reqAckDataContract(child, path, connectedPorts);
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
            appendNamedReqackReviews(child.body, path, clocks, crossings, sequence);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
            if (!block.isUninstantiated)
                appendNamedReqackReviews(block, parentPath + "." + block.getExternalName(), clocks, crossings,
                                         sequence);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (const auto* entry : array.entries)
                if (entry && !entry->isUninstantiated)
                    appendNamedReqackReviews(*entry, parentPath + "." + sv_cdccheck::generateBlockName(*entry), clocks,
                                             crossings, sequence);
        }
    }
}

void annotateFifoTransferContracts(const slang::ast::Scope& scope, const std::string& parentPath,
                                   std::vector<sv_cdccheck::CrossingReport>& crossings) {
    for (const auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            const auto& child = member.as<slang::ast::InstanceSymbol>();
            const std::string path = parentPath + "." + std::string(child.name);
            if (child.getDefinition().name == "prim_fifo_async") {
                std::unordered_set<std::string> connectedPorts;
                for (const auto* connection : child.getPortConnections()) {
                    if (!connection)
                        continue;
                    const auto* expression = connection->getExpression();
                    if (expression && expression->kind != slang::ast::ExpressionKind::EmptyArgument)
                        connectedPorts.insert(std::string(connection->port.name));
                }
                auto hasPort = [&](std::string_view name, slang::ast::ArgumentDirection direction) {
                    const auto* symbol = child.body.findPort(name);
                    if (!symbol || symbol->kind != slang::ast::SymbolKind::Port ||
                        !connectedPorts.contains(std::string(name)))
                        return false;
                    const auto& port = symbol->as<slang::ast::PortSymbol>();
                    return port.direction == direction && port.getType().isIntegral() &&
                           port.getType().getBitWidth() == 1;
                };
                using Direction = slang::ast::ArgumentDirection;
                const bool writePort = hasPort("clk_wr_i", Direction::In) && hasPort("rst_wr_ni", Direction::In) &&
                                       hasPort("wvalid_i", Direction::In) && hasPort("wready_o", Direction::Out);
                const bool readPort = hasPort("clk_rd_i", Direction::In) && hasPort("rst_rd_ni", Direction::In) &&
                                      hasPort("rvalid_o", Direction::Out) && hasPort("rready_i", Direction::In);
                for (auto& crossing : crossings) {
                    if (writePort && crossing.source_signal == path + ".fifo_wptr_gray_q")
                        crossing.fifo_transfer_contract = sv_cdccheck::FifoTransferContract{path, true};
                    else if (readPort && crossing.source_signal == path + ".fifo_rptr_gray_q")
                        crossing.fifo_transfer_contract = sv_cdccheck::FifoTransferContract{path, false};
                }
            }
            annotateFifoTransferContracts(child.body, path, crossings);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
            if (!block.isUninstantiated)
                annotateFifoTransferContracts(block, parentPath + "." + block.getExternalName(), crossings);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (const auto* entry : array.entries)
                if (entry && !entry->isUninstantiated)
                    annotateFifoTransferContracts(*entry, parentPath + "." + sv_cdccheck::generateBlockName(*entry),
                                                  crossings);
        }
    }
}

// Load a CDC YAML config: top-level `sync_cells: [...]` and
// `glitch_free_mux_cells: [...]` lists of module (definition) names. Both
// keys are optional; anything else is an error naming the key. `empty` is
// set for an empty document (0 bytes, comments only, '---'), which loads.
bool loadCdcConfigFile(const std::string& path, std::unordered_set<std::string>& mux_out,
                       std::unordered_set<std::string>& sync_out, std::string& error, bool& empty) {
    empty = false;
    std::ifstream file(path);
    if (!file.is_open()) {
        error = "cannot open file";
        return false;
    }
    std::stringstream content;
    content << file.rdbuf();
    YAML::Node root;
    try {
        root = YAML::Load(content.str());
    } catch (const YAML::Exception& ex) {
        error = "invalid YAML at line " + std::to_string(ex.mark.line + 1) + ": " + ex.msg;
        return false;
    }
    if (!root || root.IsNull()) {
        empty = true;
        return true;
    }
    if (!root.IsMap()) {
        error = "expected a mapping with 'sync_cells' and/or 'glitch_free_mux_cells' lists";
        return false;
    }
    for (const auto& item : root) {
        const auto key = item.first.as<std::string>("");
        std::unordered_set<std::string>* target = nullptr;
        if (key == "sync_cells")
            target = &sync_out;
        else if (key == "glitch_free_mux_cells")
            target = &mux_out;
        else {
            error = "unknown key '" + key + "' (expected sync_cells, glitch_free_mux_cells)";
            return false;
        }
        if (item.second.IsNull())
            continue;
        if (!item.second.IsSequence()) {
            error = "'" + key + "' must be a list of module names";
            return false;
        }
        for (const auto& value : item.second) {
            const auto name = value.IsScalar() ? value.as<std::string>("") : std::string();
            if (name.empty()) {
                error = "'" + key + "' entries must be non-empty module names";
                return false;
            }
            target->insert(name);
        }
    }
    return true;
}

// Hierarchical paths of instances whose definition is a registered
// synchronizer cell. Paths follow FFClassifier naming so destination FF paths
// can be matched by prefix.
void collectSyncCellInstances(const slang::ast::Scope& scope, const std::string& parentPath,
                              const std::function<bool(const std::string&, const std::string&)>& visit) {
    for (const auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            const auto& child = member.as<slang::ast::InstanceSymbol>();
            const std::string path = parentPath + "." + std::string(child.name);
            if (!visit(std::string(child.getDefinition().name), path))
                collectSyncCellInstances(child.body, path, visit);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
            if (block.isUninstantiated)
                continue;
            const std::string name = block.getExternalName();
            collectSyncCellInstances(block, name.empty() ? parentPath : parentPath + "." + name, visit);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (const auto* entry : array.entries) {
                if (!entry || entry->isUninstantiated)
                    continue;
                collectSyncCellInstances(*entry, parentPath + "." + sv_cdccheck::generateBlockName(*entry), visit);
            }
        }
    }
}

bool sameFile(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (fs::exists(a, ec) && fs::exists(b, ec))
        return fs::equivalent(a, b, ec);
    // A new relative output may have no existing prefix to canonicalize.
    auto resolve = [&](const fs::path& path) {
        const auto full = fs::absolute(path, ec);
        return ec ? fs::path{} : fs::weakly_canonical(full, ec);
    };
    const auto left = resolve(a);
    if (ec)
        return false;
    const auto right = resolve(b);
    return !ec && left == right;
}

std::string domainName(const sv_cdccheck::ClockDomain* domain) {
    return domain ? domain->canonical_name : std::string();
}

void printFindingSites(std::ostream& out, const sv_cdccheck::CrossingReport& c,
                       const sv_cdccheck::EndpointLocations& locations, const char* pad) {
    const auto site = [&](const char* role, const std::string& signal) {
        const auto location = locations.describe(signal);
        if (location.empty())
            return;
        out << pad << role << ": " << location;
        if (const auto writes = locations.writes(signal); !writes.empty())
            out << " (possible writes: " << writes << ")";
        out << "\n";
    };
    site("Source", c.source_signal);
    site("Destination", c.dest_signal);
}

void printFindingLine(const sv_cdccheck::CrossingReport& c,
                      const std::optional<sv_cdccheck::EndpointLocations>& locations, bool nested = false) {
    std::cout << c.id;
    if (!c.rule.empty())
        std::cout << " [" << c.rule << "]";
    if (!nested) {
        std::cout << " " << c.source_signal;
        if (c.source_domain)
            std::cout << " (" << domainName(c.source_domain) << ")";
    }
    std::cout << " -> " << c.dest_signal;
    if (c.dest_domain)
        std::cout << " (" << domainName(c.dest_domain) << ")";
    std::cout << "\n";
    if (!locations)
        return;

    const char* pad = nested ? "      " : "    ";
    printFindingSites(std::cout, c, *locations, pad);
    if (const auto& hold = c.hold_check) {
        if (const auto proof = sv_cdccheck::holdProof(*hold); !proof.kind.empty())
            std::cout << pad << proof.label;
        else
            std::cout << pad << "Data-hold " << sv_cdccheck::holdStatusToString(hold->status);
        if (hold->periodic)
            std::cout << " (periodic " << hold->periodic->status << ")";
        std::cout << ". " << hold->reason << "\n";
    }
    if (const auto& check = c.delivery_check) {
        std::cout << pad << check->name << " (" << check->clock_model << ") " << check->status;
        if (!check->trace.empty() && !check->failure.empty())
            std::cout << " at event " << check->trace.size();
        std::cout << ". " << check->reason << "\n";
    } else if (!c.rationale.empty() &&
               (!c.hold_check || c.hold_check->status == sv_cdccheck::HoldCheck::Status::Proven)) {
        std::cout << pad << c.rationale << "\n";
    }
}

// ifstream opens a directory on Linux and then reads nothing, so without
// this check a directory given as an input file loads like an empty file.
bool rejectDirectoryInput(const char* option, const std::string& path) {
    std::error_code ec;
    if (path.empty() || !fs::is_directory(path, ec))
        return true;
    std::cerr << "svlens cdc: error: " << option << " '" << path << "': not a regular file (it is a directory)\n";
    return false;
}

void bindPortClocks(const slang::ast::InstanceSymbol& top, const sv_cdccheck::SdcConstraints& sdc,
                    sv_cdccheck::ClockDatabase& db, std::vector<sv_cdccheck::SdcDiagnostic>& issues) {
    using namespace slang::ast;
    auto lookup = [&](const std::string& name) {
        const auto* sym = top.body.findPort(name);
        return sym ? sym->as_if<PortSymbol>() : nullptr;
    };
    for (const auto& rule : sdc.port_clocks) {
        const auto label = std::string(rule.input ? "input '" : "output '") + rule.name + "'";
        const auto* port = lookup(rule.name);
        if (!port || port->direction != (rule.input ? ArgumentDirection::In : ArgumentDirection::Out)) {
            issues.push_back({rule.line, label + " does not match a top port of this direction."});
            continue;
        }
        // A clock declaration can leave a domain in the database even if
        // its physical target was missing. Require both the port and source.
        const auto* clock = lookup(rule.clock);
        auto* domain = db.domainForSignal(rule.clock);
        if (!clock || clock->direction != ArgumentDirection::In || !clock->getType().isIntegral() ||
            clock->getType().getBitWidth() != 1 || !domain || !domain->source ||
            domain->source->declaration != sv_cdccheck::ClockSource::Declaration::Sgdc ||
            domain->source->origin_signal != rule.clock) {
            issues.push_back({rule.line, label + " requires a declared top clock input '" + rule.clock + "'."});
            continue;
        }
        db.sgdc_port_clocks.emplace(std::string(top.name) + "." + rule.name, domain);
    }
}

// The parser reports every command it reads: as a constraint, a skip count,
// or a warning. Nothing at all means the file held no command.
bool holdsNoSdcCommand(const sv_cdccheck::SdcConstraints& sdc) {
    return sdc.case_analysis.empty() && sdc.clocks.empty() && sdc.generated_clocks.empty() &&
           sdc.clock_groups.empty() && sdc.false_paths.empty() && sdc.max_delays.empty() &&
           sdc.multicycle_paths.empty() && sdc.warnings.empty() && sdc.skipped_clock_groups == 0 &&
           sdc.skipped_max_delays == 0 && sdc.skipped_multicycle_paths == 0;
}

// Resolve exact name/edge pairs against this design. Ambiguous names never
// select a clock, even if only one of the candidates has an open finding.
void applyClockPhases(const std::vector<sv_cdccheck::ClockPhase>& phases, const std::string& file,
                      const sv_cdccheck::ClockDatabase& db, std::vector<sv_cdccheck::CrossingReport>& crossings,
                      std::vector<sv_cdccheck::ClockPhase>& unused) {
    if (phases.empty())
        return;
    using Domain = const sv_cdccheck::ClockDomain*;
    std::map<std::pair<std::string_view, std::string_view>, Domain> domains;
    for (const auto& d : db.domains) {
        auto [it, unique] = domains.try_emplace({d->canonical_name, edgeName(d->edge)}, d.get());
        if (!unique)
            it->second = nullptr;
    }
    std::map<std::pair<Domain, Domain>, size_t> byPair;
    for (size_t i = 0; i < phases.size(); ++i) {
        const auto& p = phases[i];
        const auto from = domains.find({p.source_domain, p.source_edge});
        const auto to = domains.find({p.dest_domain, p.dest_edge});
        if (from != domains.end() && to != domains.end() && from->second && to->second)
            byPair.emplace(std::make_pair(from->second, to->second), i);
    }
    std::vector<std::shared_ptr<const sv_cdccheck::ClockPhase>> used(phases.size());
    for (auto& c : crossings) {
        if (!db.isDividedCaution(c))
            continue;
        if (auto it = byPair.find({c.source_domain, c.dest_domain}); it != byPair.end()) {
            auto& phase = used[it->second];
            if (!phase)
                phase = std::make_shared<const sv_cdccheck::ClockPhase>(phases[it->second]);
            c.clock_phase = phase;
        }
    }
    for (size_t i = 0; i < phases.size(); ++i) {
        if (!used[i]) {
            unused.push_back(phases[i]);
            std::cerr << "svlens cdc: warning: --declare '" << file << "': phase " << phases[i].id
                      << " matched no unique divided CAUTION crossing; check clock direction and sampling edges\n";
        }
    }
}

// A signal declaration (--declare) states intent structure cannot prove, so it
// applies only where that intent is the missing evidence: an asynchronous
// VIOLATION/CAUTION. Divided/related crossings stay CAUTION because a
// quasi-static or protocol declaration does not prove phase, setup or
// hold; gated, exclusive, reset, port-boundary and single-clock records
// are likewise outside its scope. INFO crossings are never touched.
bool declarationEligible(const sv_cdccheck::CrossingReport& c, const sv_cdccheck::ClockDatabase& clockDb) {
    if (c.category != sv_cdccheck::ViolationCategory::Violation &&
        c.category != sv_cdccheck::ViolationCategory::Caution)
        return false;
    return clockDb.relationshipFor(c) == "asynchronous";
}

// Which declaration kind to name in the guidance on an open asynchronous
// finding. A name heuristic only: it suggests where to look, it is not
// evidence that the kind fits, and the guidance is conditional.
std::string suggestedDeclarationKind(const sv_cdccheck::CrossingReport& c) {
    std::string text = c.source_signal + " " + c.dest_signal;
    for (auto& ch : text)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto has = [&](const char* token) { return text.find(token) != std::string::npos; };
    if (has("intr") || has("irq") || has("interrupt"))
        return "async-input";
    if (has("u_reg") || has("_reg.") || has("_reg_") || has("reg_q") || has("regbank") || has("otp") ||
        has("prim_lc") || has("u_lc") || has("_lc_") || has("lc_ctrl") || has("cfg") || has("config"))
        return "quasi-static";
    return "protocol-assumed";
}

bool hasHoldCounterexample(const sv_cdccheck::CrossingReport& c) {
    using Status = sv_cdccheck::HoldCheck::Status;
    return c.hold_check && (c.hold_check->status == Status::Violated || c.hold_check->status == Status::Conditional);
}

std::string unprovenGuidance(const sv_cdccheck::HoldCheck& check) {
    if (check.clock_replay)
        return "Data-hold remains unproven. Verify the clock source and active edges at " +
               check.clock_replay->sampling.reg + ". ";
    if (const auto& pulse = check.arrival_probe) {
        std::string note = "Data-hold remains unproven. Check the fanout of " + pulse->trigger +
                           " and arrival skew at " + pulse->dest_bit + ". ";
        if (!pulse->flipped_d.empty())
            note += pulse->source_bit + " is a fixed input that enables this modelled glitch. ";
        return note + "Verify the glitch in the synthesized logic before changing the crossing. ";
    }
    if (check.settled_data_independent)
        return "Data-hold remains unproven. Review arrival skew where the paths reconverge and check for a glitch "
               "at the receiving FF. ";
    const auto advice = sv_cdccheck::holdLimitAdvice(check);
    return "Data-hold remains unproven. " +
           (advice.empty() ? "Check the recorded assumptions and search limits." : advice) + " ";
}

void appendDeclarationGuidance(sv_cdccheck::CrossingReport& c) {
    // An assumption can exclude a witness only if the integration actually enforces it.
    if (hasHoldCounterexample(c)) {
        c.recommendation =
            "Replay the data-hold counterexample and check the launch and capture enables. " + c.recommendation;
        return;
    }
    if (c.hold_check && c.hold_check->status == sv_cdccheck::HoldCheck::Status::Unproven) {
        c.recommendation = unprovenGuidance(*c.hold_check) + c.recommendation;
        return;
    }
    // A missing enable or pulse-width contract needs its own review.
    if (c.rule == "Ac_cdc13" || c.rule == "Ac_cdc14" || !c.fifo_review.empty())
        return;
    if (c.rule == "Bus_coherency")
        return;
    if (c.sync_stages && *c.sync_stages >= 2 && c.recommendation.starts_with("[Ac_cdc11]")) {
        c.recommendation += c.recommendation.ends_with('.') ? " " : ". ";
        c.recommendation += "This branch has a local chain. Check whether independent receivers can "
                            "observe different cycles.";
        return;
    }
    if (c.recommendation.find("--declare") != std::string::npos)
        return;
    if (c.rule == "Ac_cdc15")
        return;
    const std::string kind = suggestedDeclarationKind(c);
    const char* intent = kind == "quasi-static"  ? "quasi-static configuration that is stable while it is captured"
                         : kind == "async-input" ? "asynchronous-input level or protocol that the receiver tolerates"
                                                 : "protocol assumption that structure cannot prove";
    std::string guidance = "No structural evidence clears this crossing. If, and only if, this is intentional " +
                           std::string(intent) + ", declare it as " + kind +
                           " in a --declare file (with the reason) to downgrade it on that designer "
                           "declaration; otherwise add or repair the synchronizer (or use a coherent "
                           "transfer scheme).";
    if (c.recommendation.empty())
        c.recommendation = guidance;
    else
        c.recommendation += (c.recommendation.ends_with('.') ? " " : ". ") + guidance;
}

} // namespace

bool checkCdcOptionValues(const CdcCliOptions& opts) {
    if (!opts.parseError.empty()) {
        std::cerr << "svlens cdc: error: " << opts.parseError << "\n";
        return false;
    }
    const std::vector<std::string> formats = {"md", "json", "html", "sdc", "waiver", "all"};
    if (std::find(formats.begin(), formats.end(), opts.format) == formats.end()) {
        std::cerr << "svlens cdc: error: " << commoncli::invalidChoiceError("--format", opts.format, formats) << "\n";
        return false;
    }
    if (!opts.holdFocus.empty() && !opts.holdExtraSteps) {
        std::cerr << "svlens cdc: error: --data-hold-focus requires --data-hold-extra-steps\n";
        return false;
    }
    // The parser rejects these already; this guards options built in code.
    if (opts.syncStages < 2) {
        std::cerr << "svlens cdc: error: --sync-stages requires an integer >= 2, got '" << opts.syncStages << "'\n";
        return false;
    }
    return true;
}

bool loadCdcInputs(const CdcCliOptions& opts, CdcInputs& inputs, const sv_cdccheck::SdcConstraints* sharedSgdc) {
    inputs.safeMuxCells.clear();
    inputs.safeSyncCells.clear();
    for (const auto& name : opts.userGlitchFreeMuxCells)
        inputs.safeMuxCells.insert(name);
    for (const auto& name : opts.userSyncCells)
        inputs.safeSyncCells.insert(name);

    if (!rejectDirectoryInput("--data-delivery", opts.deliveryFile) ||
        !rejectDirectoryInput("--cdc-config", opts.cdcConfigFile) ||
        !rejectDirectoryInput(opts.sgdc ? "--sgdc" : "--sdc", opts.sdcFile) ||
        !rejectDirectoryInput("--clock-yaml", opts.clockYamlFile) ||
        !rejectDirectoryInput("--waiver", opts.waiverFile) || !rejectDirectoryInput("--declare", opts.declareFile))
        return false;

    if (!opts.deliveryFile.empty()) {
        try {
            inputs.deliveries = sv_cdccheck::readDeliveryContracts(opts.deliveryFile);
        } catch (const std::runtime_error& e) {
            std::cerr << "svlens cdc: error: --data-delivery '" << opts.deliveryFile << "': " << e.what() << "\n";
            return false;
        }
    }

    // Emptiness is judged from what the loader read, never by opening the
    // path again: a pipe or process substitution can be read only once.
    if (!opts.cdcConfigFile.empty()) {
        std::string error;
        bool empty = false;
        if (!loadCdcConfigFile(opts.cdcConfigFile, inputs.safeMuxCells, inputs.safeSyncCells, error, empty)) {
            std::cerr << "svlens cdc: error: --cdc-config '" << opts.cdcConfigFile << "': " << error << "\n";
            return false;
        }
        // Only adds to the built-in cell lists, so an empty file changes
        // nothing; warn rather than stop.
        if (empty)
            std::cerr << "svlens cdc: warning: --cdc-config '" << opts.cdcConfigFile
                      << "': the file is empty or holds only comments (an empty YAML document); only the "
                         "built-in and command-line cell lists apply\n";
    }

    inputs.declaredCells = {inputs.safeMuxCells.begin(), inputs.safeMuxCells.end()};
    inputs.declaredCells.insert(inputs.safeSyncCells.begin(), inputs.safeSyncCells.end());
    const auto& muxCells = defaultSafeMuxCells();
    inputs.safeMuxCells.insert(muxCells.begin(), muxCells.end());

    if (!opts.sdcFile.empty()) {
        auto sdc = sharedSgdc  ? *sharedSgdc
                   : opts.sgdc ? sv_cdccheck::SdcParser::parseSgdc(opts.sdcFile, opts.topModule)
                               : sv_cdccheck::SdcParser::parse(opts.sdcFile);
        if (sharedSgdc && sdc.clocks.empty())
            sdc.error = "no SGDC clock declarations";
        if (!sdc.error.empty()) {
            std::cerr << "svlens cdc: error: " << (opts.sgdc ? "--sgdc" : "--sdc") << " '" << opts.sdcFile
                      << "': " << sdc.error << "\n";
            return false;
        }
        // Without SDC, clocks are inferred from the design as usual.
        if (holdsNoSdcCommand(sdc))
            std::cerr << "svlens cdc: warning: --sdc '" << opts.sdcFile
                      << "': the file is empty or holds only comments (no SDC command); no SDC constraints "
                         "are applied\n";
        for (const auto& cell : sdc.sync_cells)
            inputs.declaredCells.insert(cell.module);
        inputs.sdc = std::move(sdc);
    }

    // A scoped rule narrows only implicit sync names. Declared muxes
    // contribute no synchronization credit.
    for (const auto& name : defaultSafeSyncCells())
        if (!inputs.sdc ||
            std::ranges::none_of(inputs.sdc->sync_cells, [&](const auto& rule) { return rule.module == name; }))
            inputs.safeSyncCells.insert(name);

    if (!opts.clockYamlFile.empty()) {
        sv_cdccheck::ClockYamlParser parser;
        if (!parser.loadFile(opts.clockYamlFile)) {
            std::cerr << "svlens cdc: error: --clock-yaml '" << opts.clockYamlFile << "': " << parser.error() << "\n";
            return false;
        }
        inputs.clockYaml = std::move(parser);
    }

    // Like --clock-yaml (and conn's --waiver), the loader rejects an empty
    // document: a gating input must not silently become "no waivers".
    if (!opts.waiverFile.empty() && !inputs.waivers.loadFile(opts.waiverFile)) {
        std::cerr << "svlens cdc: error: --waiver '" << opts.waiverFile << "': " << inputs.waivers.error() << "\n";
        return false;
    }
    if (!opts.declareFile.empty() && !inputs.declarations.loadFile(opts.declareFile)) {
        std::cerr << "svlens cdc: error: --declare '" << opts.declareFile << "': " << inputs.declarations.error()
                  << "\n";
        return false;
    }
    if (inputs.sdc && !inputs.sdc->quasi_statics.empty()) {
        std::unordered_set<std::string> usedIds;
        for (const auto& d : inputs.declarations.getDeclarations())
            usedIds.insert(d.id);
        std::unordered_map<size_t, size_t> perLine;
        for (const auto& qs : inputs.sdc->quasi_statics)
            ++perLine[qs.line];
        std::unordered_map<size_t, size_t> seenLine;
        const std::string fileLabel = fs::path(opts.sdcFile).filename().string();
        for (const auto& qs : inputs.sdc->quasi_statics) {
            const size_t ordinal = ++seenLine[qs.line];
            std::string baseId = "SGDC-QUASI-STATIC-" + std::to_string(qs.line);
            if (perLine[qs.line] > 1)
                baseId += "-" + std::to_string(ordinal);
            std::string id = baseId;
            for (size_t suffix = 2; !usedIds.insert(id).second; ++suffix)
                id = baseId + "-" + std::to_string(suffix);
            sv_cdccheck::DeclarationEntry entry;
            entry.id = std::move(id);
            entry.kind = "quasi-static";
            entry.signal = qs.signal;
            entry.reason = "Declared quasi_static in SGDC (" + fileLabel + ":" + std::to_string(qs.line) + ")";
            entry.source_file = opts.sdcFile;
            entry.source_line = qs.line;
            inputs.declarations.addDeclaration(std::move(entry));
        }
    }
    return true;
}

bool prepareCdcOutputs(const CdcCliOptions& opts) {
    auto ensureDirectory = [](const fs::path& dir, const std::string& what) {
        if (dir.empty())
            return true;
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec || !fs::is_directory(dir)) {
            std::cerr << "svlens cdc: error: cannot create " << what << " '" << dir.string()
                      << "': " << (ec ? ec.message() : std::string("a file with that name exists")) << "\n";
            return false;
        }
        return true;
    };
    if (const auto error = commoncli::createOutputDirectory(opts.outputDir); !error.empty()) {
        std::cerr << "svlens cdc: error: " << error << "\n";
        return false;
    }
    if (opts.networkJson) {
        const auto net = fs::path(opts.outputDir) / "cdc_network.json";
        if ((!opts.dumpGraphFile.empty() && sameFile(net, opts.dumpGraphFile)) ||
            (!opts.svaOutputFile.empty() && sameFile(net, opts.svaOutputFile)) ||
            (!opts.waiverFile.empty() && sameFile(net, opts.waiverFile))) {
            std::cerr << "svlens cdc: error: --network-json conflicts with another file at '" << net.string() << "'\n";
            return false;
        }
    }
    if (!opts.holdVcdDir.empty() && !ensureDirectory(opts.holdVcdDir, "--data-hold-vcd directory"))
        return false;
    if (!opts.dumpGraphFile.empty() &&
        !ensureDirectory(fs::path(opts.dumpGraphFile).parent_path(), "--dump-graph directory"))
        return false;
    if (!opts.svaOutputFile.empty() &&
        !ensureDirectory(fs::path(opts.svaOutputFile).parent_path(), "--emit-sva directory"))
        return false;
    return true;
}

sv_cdccheck::AnalysisResult analyzeCdcCompilation(slang::ast::Compilation& compilation, const CdcCliOptions& opts,
                                                  const CdcInputs& inputs) {
    compilation.getRoot();
    compilation.getAllDiagnostics();
    // Function bodies are summarized once for the whole analysis.
    sv_cdccheck::SubroutineReadsCache subroutineReads(opts.deepTasks);

    if (!opts.quiet)
        std::cout << "svlens cdc: Design elaborated successfully.\n";

    sv_cdccheck::ClockDatabase clockDb;
    sv_cdccheck::ClockTreeAnalyzer clockAnalyzer(compilation, clockDb);

    // Glitch-free mux registry: built-in defaults ∪ --glitch-free-mux-cell ∪
    // --cdc-config. Synchronizer cells are resolved to instances below.
    clockAnalyzer.setSafeMuxCells(inputs.safeMuxCells);
    if (opts.verbose) {
        std::cout << "  Safe glitch-free mux cells: " << inputs.safeMuxCells.size() << "\n";
        std::cout << "  Safe sync cells: " << inputs.safeSyncCells.size() << "\n";
    }

    std::vector<sv_cdccheck::SdcDiagnostic> unresolvedTargets;
    std::vector<sv_cdccheck::SdcFalsePath> sdcFalsePaths;
    std::vector<sv_cdccheck::SdcMaxDelay> sdcMaxDelays;
    std::vector<sv_cdccheck::SdcMulticyclePath> sdcMulticyclePaths;
    if (inputs.sdc) {
        const auto& sdc = *inputs.sdc;
        if (opts.verbose)
            std::cout << (opts.sgdc ? "  Loading SGDC: " : "  Loading SDC: ") << opts.sdcFile << "\n";
        for (const auto& warning : sdc.warnings)
            std::cerr << "svlens cdc: warning: " << opts.sdcFile << ":" << warning.line << ": " << warning.message
                      << "\n";
        if (sdc.skipped_clock_groups)
            std::cerr << "svlens cdc: warning: skipped " << sdc.skipped_clock_groups
                      << " unsupported set_clock_groups command(s); CDC relationships may be incomplete\n";
        if (sdc.skipped_max_delays)
            std::cerr << "svlens cdc: warning: skipped " << sdc.skipped_max_delays
                      << " unsupported or invalid set_max_delay command(s); timing context may be incomplete\n";
        if (sdc.skipped_multicycle_paths)
            std::cerr << "svlens cdc: warning: skipped " << sdc.skipped_multicycle_paths
                      << " unsupported or invalid set_multicycle_path command(s); timing context may be incomplete\n";
        sdcFalsePaths = sdc.false_paths;
        sdcMaxDelays = sdc.max_delays;
        sdcMulticyclePaths = sdc.multicycle_paths;
        clockAnalyzer.loadSdc(sdc);
    }

    if (inputs.clockYaml) {
        if (opts.verbose)
            std::cout << "  Loading clock YAML: " << opts.clockYamlFile << "\n";
        inputs.clockYaml->addSources(clockDb);
        if (opts.verbose)
            std::cout << "  Clock sources from YAML: " << inputs.clockYaml->getConfig().clock_sources.size() << "\n";
    }

    clockAnalyzer.analyze();
    if (inputs.sdc) {
        unresolvedTargets = clockAnalyzer.checkSdcTargets();
        if (!opts.extendedChecks && !inputs.sdc->reset_synchronizers.empty())
            std::cerr << "svlens cdc: warning: SGDC reset_synchronizer checks require --extended-checks "
                         "(--cdc-extended-checks with svlens all)\n";
        if (!inputs.sdc->port_clocks.empty()) {
            if (!opts.extendedChecks)
                std::cerr << "svlens cdc: warning: SGDC input/output clock checks require --extended-checks\n";
            else
                for (const auto* top : compilation.getRoot().topInstances)
                    if (top && top->name == opts.topModule)
                        bindPortClocks(*top, *inputs.sdc, clockDb, unresolvedTargets);
        }
        for (const auto& warning : unresolvedTargets)
            std::cerr << "svlens cdc: warning: " << opts.sdcFile << ":" << warning.line << ": " << warning.message
                      << "\n";
    }
    if (clockAnalyzer.skippedSdcRelationshipGroups())
        std::cerr << "svlens cdc: warning: skipped " << clockAnalyzer.skippedSdcRelationshipGroups()
                  << " SDC clock relationship group(s) with unresolved, ambiguous, or overlapping clocks\n";

    auto classifier = std::make_unique<sv_cdccheck::FFClassifier>(compilation, clockDb);
    classifier->analyze();
    if (opts.checkClockMux) {
        // The classifier adds the clocks of flops in generate blocks.
        clockAnalyzer.detectUnsafeCombClocks();
        for (auto& src : clockDb.sources)
            if (src->type == sv_cdccheck::ClockSource::Type::AutoDetected &&
                clockDb.mux_events.contains(src->origin_signal))
                src->is_unsafe_comb_clock = true;
    }

    if (opts.verbose) {
        std::cout << "  Clock sources: " << clockDb.sources.size() << "\n";
        for (const auto& src : clockDb.sources)
            std::cout << "    " << src->name << " (" << src->origin_signal << ")\n";
    }

    if (inputs.clockYaml) {
        // Resolve once, including clocks discovered only on event controls.
        // Keep explicit YAML groups ahead of inferred relationships.
        auto& relationships = clockDb.relationships;
        const auto known = relationships.size();
        const auto unresolved = inputs.clockYaml->applyGroups(clockDb);
        std::rotate(relationships.begin(), relationships.begin() + known, relationships.end());
        for (const auto& name : unresolved)
            std::cerr << "svlens cdc: warning: --clock-yaml '" << opts.clockYamlFile << "': domain group clock '"
                      << name << "' matches no clock in the design; its relationships are ignored\n";
    }

    if (!opts.quiet)
        std::cout << "  FFs detected: " << classifier->getFFNodes().size() << "\n";

    for (const auto& err : classifier->getErrors())
        std::cerr << "svlens cdc: error: " << err.hier_path << ": " << err.message << "\n";

    sv_cdccheck::ConnectivityBuilder connectivity(compilation, classifier->getFFNodes());
    std::vector<sv_cdccheck::CrossingReport> boundaries;
    std::vector<sv_cdccheck::OutputRoute> outputRoutes;
    sv_cdccheck::AnalysisResult result;
    // The synchronizer verifier needs exact lanes and observable first-stage
    // taps even when the extra boundary diagnostics are disabled.
    // Crossing-source fanout at an output port is part of the default
    // checks: a raw source flop combined combinationally with its
    // synchronized copy at an output port has no FF-to-FF crossing, so
    // default mode used to miss it entirely. Other port findings and
    // the structural port summary stay behind --extended-checks, whose
    // reset domain findings would otherwise flood the report.
    if (opts.needsNetwork())
        result.logic_paths = std::make_shared<sv_cdccheck::LogicPaths>();
    connectivity.analyzeWithRoutes(outputRoutes, &boundaries,
                                   opts.extendedChecks ? &result.structural.emplace().ports : nullptr, &clockDb,
                                   result.logic_paths.get());
    if (!clockDb.sgdc_port_clocks.empty()) {
        std::unordered_set<std::string> used;
        for (const auto& port : result.structural->ports)
            if (!port.domains.empty())
                used.insert(port.port);
        for (const auto& rule : inputs.sdc->port_clocks) {
            const auto path = opts.topModule + "." + rule.name;
            if (clockDb.sgdc_port_clocks.contains(path) && !used.contains(path))
                unresolvedTargets.push_back({rule.line, "No FF domain found at port '" + path + "'."});
        }
    }

    if (opts.verbose)
        std::cout << "  FF-to-FF edges: " << connectivity.getEdges().size() << "\n";

    sv_cdccheck::CrossingDetector detector(connectivity.getEdges(), clockDb);
    if (!sdcFalsePaths.empty())
        detector.setFalsePaths(sdcFalsePaths);
    if (!sdcMaxDelays.empty())
        detector.setMaxDelays(sdcMaxDelays);
    if (!sdcMulticyclePaths.empty())
        detector.setMulticyclePaths(sdcMulticyclePaths);
    detector.analyze();
    auto crossings = detector.releaseCrossings();
    classifier->proveShifts(crossings, connectivity.getEdges(), outputRoutes);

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
            r.source_signal = !ff->clock_path.empty() ? ff->clock_path : ff->domain->source->origin_signal;
            r.dest_signal = ff->hier_path;
            r.dest_domain = ff->domain;
            r.sync_type = sv_cdccheck::SyncType::None;
            r.rule = "Ac_cdc05";
            r.relationship = "not_applicable";
            r.rationale = "The flop's clock net is driven by combinational logic (for example a clock mux), "
                          "which can glitch. This is a single-clock structural finding, so no clock-pair "
                          "relationship applies.";
            r.recommendation = "[Ac_cdc05] Flop clock is driven by a "
                "combinational expression. Use a glitch-free clock mux "
                "primitive (e.g. BUFGCTRL / ICG_MUX / prim_clock_mux2) "
                "or declare the mux output as an SDC generated clock. "
                "User-configurable safe-cell list: --glitch-free-mux-cell "
                "<name> or --cdc-config <yaml>.";
            crossings.push_back(std::move(r));
        }
        sv_cdccheck::dropSafeClockRecords(compilation, clockDb, classifier->getFFNodes(), connectivity.getEdges(),
                                          crossings, inputs.safeMuxCells);
    }

    // Only instances below a top qualify: a block-level run whose top happens
    // to be named like a sync cell ('sync', 'sync_2ff', ...) is the design
    // under review, not a trusted synchronizer.
    sv_cdccheck::SyncVerifier verifier(crossings, classifier->getFFNodes(), connectivity.getEdges(), &clockDb);
    std::unordered_map<std::string, std::vector<const sv_cdccheck::SgdcSyncCell*>> scoped;
    if (inputs.sdc)
        for (const auto& cell : inputs.sdc->sync_cells)
            scoped[cell.module].push_back(&cell);
    size_t syncCellInstances = 0;
    auto visitCell = [&](const std::string& name, const std::string& path) {
        // Prefer a matching SGDC rule so the visible payload still
        // receives data-hold review. Explicit sync cells cover other pairs.
        const auto it = scoped.find(name);
        if (it != scoped.end())
            for (const auto* rule : it->second)
                verifier.addSyncCellInstance(path, rule);
        if (inputs.safeSyncCells.contains(name)) {
            verifier.addSyncCellInstance(path);
            ++syncCellInstances;
            return true;
        }
        if (it != scoped.end())
            ++syncCellInstances;
        return false;
    };
    for (const auto* top : compilation.getRoot().topInstances) {
        if (top)
            collectSyncCellInstances(top->body, std::string(top->name), visitCell);
    }
    if (opts.verbose)
        std::cout << "  Sync cell instances: " << syncCellInstances << "\n";

    verifier.setExtendedChecks(opts.extendedChecks);
    verifier.setOutputRoutes(outputRoutes);
    verifier.setRequiredStages(opts.syncStages);
    verifier.analyze(&compilation);
    if (opts.holdDepth)
        verifier.setHoldDepth(opts.holdDepth);
    if (opts.holdMaxSteps)
        verifier.setHoldMaxSteps(opts.holdMaxSteps);
    if (opts.holdBddNodes)
        verifier.setHoldBddNodes(opts.holdBddNodes);
    verifier.setHoldPeriodic(opts.holdPeriodic);
    auto direct = verifier.reviewPayloadHold(compilation, !opts.holdVcdDir.empty(), opts.holdExtraSteps,
                                             opts.holdDirect, opts.holdFocus);
    verifier.reviewFifoProtocols(compilation);
    // Bind only after the data and control checks. A reset declaration
    // must not make a crossing disappear from the connectivity graph.
    if (inputs.sdc && !inputs.sdc->resets.empty()) {
        auto uses = classifier->bindSgdcResets();
        for (const auto& reset : inputs.sdc->resets) {
            const auto& use = uses[reset.path];
            if (opts.verbose)
                std::cout << "  SGDC reset " << reset.path << " -value " << reset.high
                          << (reset.synchronous ? " -sync" : "") << ": " << use.matches << " matched FFs\n";
            if (reset.synchronous || (use.matches && !use.polarity_conflict))
                continue;
            const auto label = "reset '" + reset.path + "'";
            if (std::ranges::any_of(unresolvedTargets, [&](const auto& d) { return d.message.starts_with(label); }))
                continue;
            auto message = label + (use.polarity_conflict ? ": polarity conflicts with an asynchronous reset edge"
                                                          : ": no matching asynchronous reset guard, so only the "
                                                            "data-hold check and the proof of Gray codes can "
                                                            "use it, if a top input or its inverse drives it");
            unresolvedTargets.push_back({reset.line, message});
            std::cerr << "svlens cdc: warning: " << opts.sdcFile << ":" << reset.line << ": " << message << "\n";
        }
    }
    if (opts.extendedChecks) {
        if (opts.sgdc)
            verifier.reviewSgdc(boundaries);
        sv_cdccheck::appendClockRules(compilation, clockDb, classifier->getFFNodes(), connectivity.getEdges(),
                                      opts.syncStages, crossings, inputs.safeMuxCells, opts.checkClockMux);
        sv_cdccheck::appendResetRules(compilation, clockDb, classifier->getFFNodes(), connectivity.getEdges(),
                                      opts.syncStages, crossings, *result.structural, outputRoutes);
        checkSetup(compilation, inputs, clockDb, connectivity.getEdges(), classifier->getFFNodes(), unresolvedTargets,
                   clockAnalyzer.skippedSdcRelationshipGroups(), crossings);
    }
    for (auto& report : boundaries)
        crossings.push_back(std::move(report));

    subroutineReads.noteLostEffects(compilation.getRoot());
    // An initial or final block has no FF whose paths a skipped call could hide.
    std::set<slang::SourceLocation> unclocked;
    if (!subroutineReads.taskLimits().empty())
        compilation.getRoot().visit(slang::ast::makeVisitor([&](auto&, const slang::ast::ProceduralBlockSymbol& block) {
            if (block.procedureKind == slang::ast::ProceduralBlockKind::Initial ||
                block.procedureKind == slang::ast::ProceduralBlockKind::Final)
                block.getBody().visit(
                    slang::ast::makeVisitor([&](auto& visitor, const slang::ast::CallExpression& call) {
                        unclocked.insert(call.sourceRange.start());
                        visitor.visitDefault(call);
                    }));
        }));
    // A skipped task can leave no FF edge at all, even in the default report.
    for (const auto& stop : subroutineReads.taskLimits()) {
        if (unclocked.contains(stop.call))
            continue;
        auto& row = crossings.emplace_back();
        row.id = "INFO-SETUP-0";
        row.rule = "Setup_task";
        row.severity = sv_cdccheck::Severity::Info;
        row.source_signal = stop.task;
        row.dest_signal = "task expansion";
        row.relationship = "not_applicable";
        row.task_limit = std::make_shared<sv_cdccheck::TaskLimit>(stop);
        if (stop.kind == "local_value") {
            row.dest_signal = stop.signal;
            row.rationale = "Could not establish the previous value of every required bit of " + stop.signal +
                            ". Register writes and crossings through this call may be missing.";
            row.recommendation = "[Setup_task] Check for unwritten slices or a skipped assignment. Assign every used "
                                 "bit on all paths before reading it. Use explicit state if the value must persist.";
            continue;
        }
        if (stop.kind == "write_value") {
            row.dest_signal = stop.signal;
            if (const auto& context = stop.context; context && !context->target_kind.empty()) {
                const auto& cause = context->cause;
                const auto* target = context->target_kind == "argument" ? "task argument "
                                     : context->target_kind == "local"  ? "task local "
                                                                        : "register ";
                const auto* reason = cause == "indexed_write"    ? "The function contains an unresolved indexed write."
                                     : cause == "loop_condition" ? "The loop condition could not be evaluated."
                                     : cause == "loop_initial"   ? "The initial counter value is unknown."
                                     : cause == "loop_step"      ? "The next counter value is unknown."
                                     : cause == "loop_body"      ? "The loop body could not be expanded."
                                     : cause == "loop_header"    ? "The loop header is unsupported."
                                                                 : "The function body could not be expanded.";
                row.rationale = std::string("Could not resolve ") + target + stop.signal + ". " + reason +
                                " Register writes and crossings through this call may be missing.";
                row.recommendation =
                    cause == "indexed_write"
                        ? "[Setup_task] Trace the address, selected bits and prior value. Check side effects in the index and right-hand side before expanding this call."
                    : cause == "loop_body" || cause == "function_body"
                        ? "[Setup_task] Trace the function result through local assignments and branches. Check which inputs reach the sampled value."
                        : "[Setup_task] Check the counter width, initial value, condition and step. Verify input-dependent iterations separately.";
                continue;
            }
            row.rationale = "Could not resolve the value sampled by " + stop.signal +
                            " in this task. Register writes and crossings through this call may be missing.";
            row.recommendation = "[Setup_task] Trace the right-hand side of this assignment through the called "
                                 "functions. Check which inputs reach the final value on each branch.";
            continue;
        }
        if (stop.kind == "argument_order") {
            row.dest_signal = stop.signal;
            row.rationale = "Task arguments share " + stop.signal +
                            " and at least one writes it. Evaluation order can change the sampled values. "
                            "Register writes and crossings through this call may be missing.";
            row.recommendation = "[Setup_task] Evaluate the arguments in separate blocking assignments in the intended "
                                 "order, then pass the saved values to the task.";
            continue;
        }
        if (stop.kind == "checker") {
            row.rationale = "svlens does not analyze the body of a checker, and this one drives a signal outside of "
                            "it. Registers and crossings through it may be missing.";
            row.recommendation = "[Setup_task] Trace the outputs of the checker by hand, or write it as a module.";
            continue;
        }
        if (stop.kind == "unsupported" && stop.task.starts_with('$')) {
            row.rationale = "The value of this system call is used, so svlens does not analyze its output arguments. "
                            "Registers and crossings that they write may be missing.";
            row.recommendation = "[Setup_task] Make the call a statement of its own, or trace its outputs by hand.";
            continue;
        }
        if (stop.kind == "unsupported") {
            row.rationale = "Task expansion does not support a statement or expression at this location. Register "
                            "writes and crossings through this call may be missing.";
            row.recommendation = "[Setup_task] Inspect the statement at the reported location and trace its register "
                                 "writes by hand, or rewrite it with separate assignments.";
            continue;
        }
        const auto unit = stop.kind == "expressions"        ? "expression visits"
                          : stop.kind == "forwarding"       ? "forwarding calls"
                          : stop.kind == "statements"       ? "statements"
                          : stop.kind == "expression_depth" ? "levels of expression nesting"
                                                            : "nested task calls";
        row.rationale = "Task expansion reached the limit of " + std::to_string(stop.limit) + " " + unit +
                        ". Register writes and crossings through this call may be missing.";
        row.recommendation =
            opts.deepTasks
                ? "[Setup_task] Inspect the call site and check its register writes in a smaller example."
                : "[Setup_task] Retry with --deep-tasks for a larger expansion budget. Check the register writes if the "
                  "call still exceeds the limit.";
    }

    // Record the clock boundary of a named req/ack primitive even when its
    // internal FF graph is opaque to the generic crossing detector. A name
    // and port signature merit CAUTION, not a claim of safe synchronization.
    int reqackSequence = 0;
    for (const auto* top : compilation.getRoot().topInstances) {
        if (top && top->name == opts.topModule) {
            result.top = top;
            appendNamedReqackReviews(top->body, std::string(top->name), clockDb, crossings, reqackSequence);
            annotateFifoTransferContracts(top->body, std::string(top->name), crossings);
        }
    }

    if (!inputs.deliveries.empty()) {
        const bool missingMode = inputs.sdc && clockDb.clock_case_analysis.empty() &&
                                 (!inputs.sdc->case_analysis.empty() || !inputs.sdc->sgdc_case_analysis.empty());
        sv_cdccheck::reviewDelivery(compilation, clockDb, inputs.deliveries, opts.topModule, opts.holdDepth,
                                    opts.holdBddNodes, opts.holdMaxSteps, missingMode, crossings);
    }

    // Each phase numbers the records it makes or reclassifies, so a crossing
    // that sync verification turned from VIOLATION-1 into INFO-1 left a gap and
    // the only violation could read VIOLATION-3. Number each id series
    // (VIOLATION-, CAUTION-REQACK-, ...) anew in report order.
    std::unordered_map<std::string, int> idSequence;
    for (auto& c : crossings) {
        const auto dash = c.id.rfind('-');
        if (dash == std::string::npos)
            continue;
        const auto series = c.id.substr(0, dash + 1);
        c.id = series + std::to_string(++idSequence[series]);
    }

    // Apply waivers and declarations. A waived crossing keeps its original
    // id and category in its waiver record and is renumbered WAIVED-n so no
    // report lists it as an open VIOLATION-n. A declaration-downgraded
    // crossing likewise keeps its original id/category in its declaration
    // record and continues the INFO-n series, leaving a gap in the
    // VIOLATION/CAUTION series (as waiving does). A waiver wins over a
    // declaration on the same crossing; the declaration still counts as
    // used, so it is not reported stale. Open asynchronous findings that
    // neither applies to gain conditional --declare guidance.
    const auto& waivers = inputs.waivers.getWaivers();
    if (opts.verbose && !opts.waiverFile.empty())
        std::cout << "  Waivers loaded: " << waivers.size() << "\n";
    const auto& declarations = inputs.declarations.getDeclarations();
    const auto& phases = inputs.declarations.getClockPhases();
    if (opts.verbose && (!opts.declareFile.empty() || !declarations.empty() || !phases.empty()))
        std::cout << "  Declarations loaded: " << declarations.size() + phases.size() << "\n";
    applyClockPhases(phases, opts.declareFile, clockDb, crossings, result.unused_clock_phases);
    std::vector<bool> waiverUsed(waivers.size(), false);
    std::vector<bool> declarationUsed(declarations.size(), false);
    svlens::InlineWaiver inlineWaiver;
    std::unordered_map<std::string, slang::SourceLocation> ffLocations;
    for (const auto& ff : classifier->getFFNodes())
        ffLocations.emplace(ff->hier_path, ff->location);
    int waivedSequence = 0;
    int infoSequence = 0;
    for (const auto& c : crossings) {
        if (!c.id.starts_with("INFO-"))
            continue;
        const auto suffix = c.id.substr(5);
        if (!suffix.empty() &&
            std::all_of(suffix.begin(), suffix.end(), [](unsigned char ch) { return std::isdigit(ch); }))
            infoSequence = std::max(infoSequence, std::stoi(suffix));
    }
    for (auto& c : crossings) {
        const bool eligible = declarationEligible(c, clockDb);
        std::vector<size_t> declarationMatches;
        if (eligible) {
            declarationMatches = inputs.declarations.findDeclarationIndices(c.source_signal, c.dest_signal);
            for (const auto index : declarationMatches)
                declarationUsed[index] = true;
        }
        std::optional<sv_cdccheck::WaiverRecord> record;
        // The first matching entry is the one recorded; every other entry
        // that matches is still in use (shadowed, not stale).
        if (const auto matches = inputs.waivers.findWaiverIndices(c.source_signal, c.dest_signal); !matches.empty()) {
            for (const auto index : matches)
                waiverUsed[index] = true;
            const auto& w = waivers[matches.front()];
            record = sv_cdccheck::WaiverRecord{w.id, w.crossing, w.pattern, w.reason, w.owner, w.date};
        } else if (const auto it = ffLocations.find(c.dest_signal);
                   it != ffLocations.end() &&
                   inlineWaiver.matches(compilation.getSourceManager(), it->second, {c.rule}, c.dest_signal, true)) {
            record = sv_cdccheck::WaiverRecord{};
            record->inline_comment = true;
        }
        if (record) {
            record->original_id = c.id;
            record->original_category = c.category;
            c.category = sv_cdccheck::ViolationCategory::Waived;
            c.id = "WAIVED-" + std::to_string(++waivedSequence);
            c.waiver = std::move(record);
            continue;
        }
        if (!declarationMatches.empty()) {
            const auto& d = declarations[declarationMatches.front()];
            sv_cdccheck::DeclarationRecord declaration{d.id,     d.kind,  d.signal, d.crossing, d.pattern,
                                                       d.reason, d.owner, d.date,   c.id,       c.category};
            c.category = sv_cdccheck::ViolationCategory::Info;
            c.severity = sv_cdccheck::Severity::Info;
            c.id = "INFO-" + std::to_string(++infoSequence);
            c.rationale += (c.rationale.empty() ? "" : " ") + std::string("declared: ") + d.kind + " (" + d.id +
                           "); downgraded to INFO on the designer's declaration, not on structural evidence. "
                           "Declaration reason: " +
                           d.reason;
            const std::string review = c.fifo_review.empty() ? "" : " " + c.recommendation;
            c.recommendation = "Declared " + d.kind + " by " + d.id + ": " + d.reason +
                               ". This INFO rests on the designer's declaration, not structural evidence; if the "
                               "assumption does not hold, remove the declaration and add or repair the "
                               "synchronizer (or use a coherent transfer scheme)." +
                               review;
            if (hasHoldCounterexample(c))
                c.recommendation =
                    "Check that the declared environment excludes the data-hold counterexample. " + c.recommendation;
            else if (c.hold_check && c.hold_check->status == sv_cdccheck::HoldCheck::Status::Unproven)
                c.recommendation = unprovenGuidance(*c.hold_check) + c.recommendation;
            c.declaration = std::move(declaration);
            continue;
        }
        if (eligible)
            appendDeclarationGuidance(c);
    }

    for (size_t i = 0; i < waivers.size(); ++i) {
        if (waiverUsed[i])
            continue;
        const auto& w = waivers[i];
        result.unused_waivers.push_back(
            sv_cdccheck::WaiverRecord{w.id, w.crossing, w.pattern, w.reason, w.owner, w.date});
        std::cerr << "svlens cdc: warning: --waiver '" << opts.waiverFile << "': waiver " << w.id
                  << " matched no crossing; remove it or update its crossing/pattern\n";
    }
    for (size_t i = 0; i < declarations.size(); ++i) {
        if (declarationUsed[i])
            continue;
        const auto& d = declarations[i];
        if (!d.source_file.empty() && verifier.matchedAuxiliarySignal(d.signal))
            continue;
        result.unused_declarations.push_back(
            sv_cdccheck::DeclarationRecord{d.id, d.kind, d.signal, d.crossing, d.pattern, d.reason, d.owner, d.date});
        if (!d.source_file.empty()) {
            std::cerr << "svlens cdc: warning: --sgdc '" << d.source_file << "':" << d.source_line << ": quasi_static '"
                      << d.signal << "' (" << d.id
                      << ") matched no eligible asynchronous VIOLATION/CAUTION crossing; remove it or update its "
                         "-name pattern\n";
        } else {
            std::cerr << "svlens cdc: warning: --declare '" << opts.declareFile << "': declaration " << d.id
                      << " matched no eligible asynchronous VIOLATION/CAUTION crossing; remove it or update its "
                         "signal/crossing/pattern\n";
        }
    }

    // Checks above append rows without reordering them. Do this before
    // filtering, and after even the declaration/waiver guidance is final.
    if (!opts.holdFocus.empty() && !std::ranges::any_of(crossings, [](const auto& row) {
            return row.hold_check && row.hold_check->focused_retry;
        })) {
        const bool found =
            std::ranges::any_of(crossings, [&](const auto& row) { return row.dest_signal == opts.holdFocus; });
        std::cerr << "svlens cdc: warning: --data-hold-focus '" << opts.holdFocus << "' ran no extra search. "
                  << (found ? "Only step-limited checks with a larger allowed step budget qualify.\n"
                            : "Use the exact destination FF path.\n");
    }
    if (!opts.holdDirect.empty() && direct.empty()) {
        const bool checked = std::ranges::any_of(
            crossings, [&](const auto& row) { return row.dest_signal == opts.holdDirect && row.hold_check; });
        std::cerr << "svlens cdc: warning: --data-hold-direct '" << opts.holdDirect
                  << "' matched no unchecked Ac_cdc04 direct-copy CAUTION. "
                  << (checked ? "A crossing at this destination already has a data-hold result. See hold_check.\n"
                              : "Use the exact destination FF path.\n");
    }
    for (auto& [index, check] : direct)
        crossings[index].hold_check = std::move(check);
    if (opts.ignoreGated) {
        crossings.erase(std::remove_if(crossings.begin(), crossings.end(),
                                       [](const sv_cdccheck::CrossingReport& c) {
                                           return c.severity == sv_cdccheck::Severity::Low;
                                       }),
                        crossings.end());
    }

    result.sourceManager = compilation.getSourceManager();
    result.clock_db = std::move(clockDb);
    result.crossings = std::move(crossings);
    result.ff_nodes = classifier->releaseFFNodes();
    result.edges = connectivity.releaseEdges();
    return result;
}

bool emitCdcReports(const CdcCliOptions& opts, const sv_cdccheck::AnalysisResult& result) {
    auto writeFailed = [](const fs::path& path) {
        std::cerr << "svlens cdc: error: cannot write '" << path.string()
                  << "' (permission denied, disk full, or not a writable file)\n";
        return false;
    };

    if (!opts.holdVcdDir.empty()) {
        const auto failed = sv_cdccheck::ReportGenerator(result).generateHoldVcd(opts.holdVcdDir);
        if (!failed.empty())
            return writeFailed(failed);
    }
    bool svaWritten = false;
    if (!opts.svaOutputFile.empty()) {
        sv_cdccheck::ReportGenerator svaReport(result);
        svaWritten = svaReport.generateSVA(opts.svaOutputFile, opts.topModule);
        if (!svaWritten)
            return writeFailed(opts.svaOutputFile);
    }
    sv_cdccheck::ReportGenerator report(result, svaWritten);

    const fs::path dir(opts.outputDir);
    const bool all = opts.format == "all";
    if ((opts.format == "md" || all) && !report.generateMarkdown(dir / "cdc_report.md"))
        return writeFailed(dir / "cdc_report.md");
    if ((opts.format == "json" || all) && !report.generateJSON(dir / "cdc_report.json"))
        return writeFailed(dir / "cdc_report.json");
    if (opts.networkJson && !report.generateNetworkJSON(dir / "cdc_network.json"))
        return writeFailed(dir / "cdc_network.json");
    if (opts.writesHtml() && !report.generateHTML(dir / "cdc_report.html", opts.topModule, opts.gui, opts.rtlContext))
        return writeFailed(dir / "cdc_report.html");
    if ((opts.format == "sdc" || all) && !report.generateSDC(dir / "cdc_constraints.sdc"))
        return writeFailed(dir / "cdc_constraints.sdc");
    if (opts.format == "waiver" || all) {
        const auto templatePath = dir / "cdc_waiver_template.yaml";
        if (!opts.waiverFile.empty() && sameFile(templatePath, opts.waiverFile)) {
            // Never replace the reviewed waiver file this run just applied.
            std::cerr << "svlens cdc: warning: not writing the waiver template over the --waiver file '"
                      << opts.waiverFile << "'; keep reviewed waivers outside the output directory\n";
        } else if (!report.generateWaiverTemplate(templatePath, opts.strict)) {
            return writeFailed(templatePath);
        }
    }
    if (!opts.dumpGraphFile.empty() && !report.generateDOT(opts.dumpGraphFile))
        return writeFailed(opts.dumpGraphFile);
    return true;
}

void printCdcSummary(const CdcCliOptions& opts,
                     const sv_cdccheck::AnalysisResult& result) {
    // Every mode lists the findings that set the exit code: VIOLATIONs, plus
    // CAUTIONs with --strict.
    const auto violations = result.violation_count();
    const auto cautions = result.caution_count();
    size_t declaredWitnesses = 0;
    const bool detailed = !opts.quiet && !opts.groupBySource;
    std::optional<sv_cdccheck::EndpointLocations> locations;
    const auto ensureLocations = [&] {
        if (detailed && !locations)
            locations.emplace(result);
    };
    for (const auto& c : result.crossings) {
        // A missing binding can silently disable a requested contract. Name
        // it even when this mode only prints the exit-relevant findings.
        if (c.category == sv_cdccheck::ViolationCategory::Caution && c.delivery_check &&
            (!opts.strict || opts.groupBySource || opts.quiet))
            std::cerr << "svlens cdc: warning: " << c.id << " [" << c.rule << "] " << c.delivery_check->name << " "
                      << c.delivery_check->status << ". " << c.delivery_check->reason << "\n";
        const bool hiddenCaution = c.category == sv_cdccheck::ViolationCategory::Caution && !(opts.strict && detailed);
        if ((!c.declaration && !hiddenCaution) || !c.hold_check ||
            c.hold_check->status == sv_cdccheck::HoldCheck::Status::Proven)
            continue;
        const auto& hold = *c.hold_check;
        std::cerr << "svlens cdc: warning: " << c.id << " [" << c.rule << "]";
        if (c.declaration)
            std::cerr << " (was " << c.declaration->original_id << ")";
        std::cerr << " " << c.source_signal << " -> " << c.dest_signal << " data-hold "
                  << sv_cdccheck::holdStatusToString(hold.status);
        if (hold.periodic)
            std::cerr << ", periodic " << hold.periodic->status;
        if (hold.status == sv_cdccheck::HoldCheck::Status::Conditional)
            std::cerr << " under the reported power-up and reset conditions";
        std::cerr << ". " << hold.reason;
        if (c.declaration && hasHoldCounterexample(c)) {
            ++declaredWitnesses;
            std::cerr << " Check that declaration " << c.declaration->id << " excludes this counterexample.";
        } else if (c.declaration) {
            std::cerr << " Verify declaration " << c.declaration->id << " independently.";
        }
        std::cerr << "\n";
        ensureLocations();
        if (locations)
            printFindingSites(std::cerr, c, *locations, "    ");
    }
    if (violations || (opts.strict && cautions)) {
        if (!opts.quiet)
            std::cout << (opts.groupBySource ? "\n  === CDC Findings by Source ===\n" : "\n  === CDC Findings ===\n");
        const char* indent = opts.quiet ? "" : "  ";
        if (opts.groupBySource) {
            sv_cdccheck::ReportGenerator(result).writeFindingsBySource(std::cout, opts.strict, indent);
        } else {
            ensureLocations();
            const sv_cdccheck::PortInputGroups inputs(result, opts.strict && !opts.quiet);
            for (const auto& c : result.crossings) {
                if (inputs.nested.contains(&c))
                    continue;
                if (const auto it = inputs.branches.find(&c); it != inputs.branches.end()) {
                    std::cout << indent << "Input " << c.source_signal << " (" << it->second.size()
                              << " VIOLATION, 1 CAUTION)\n";
                    for (const auto* branch : it->second) {
                        std::cout << indent << "  ";
                        printFindingLine(*branch, locations, true);
                    }
                    std::cout << indent << "  " << c.id << " [Port_input] receivers:";
                    for (size_t i = 0; i < c.path.size(); ++i) {
                        std::cout << (i ? ", " : " ") << c.path[i];
                        if (c.path[i] == c.dest_signal && c.dest_domain)
                            std::cout << " (" << domainName(c.dest_domain) << ")";
                    }
                    std::cout << "\n";
                    continue;
                }
                if (c.category == sv_cdccheck::ViolationCategory::Violation ||
                    (opts.strict && c.category == sv_cdccheck::ViolationCategory::Caution)) {
                    std::cout << indent;
                    printFindingLine(c, locations);
                }
            }
        }
    }

    // A passing gate with open CAUTIONs must say so: without --strict those
    // findings (comb-before-sync, wide bus, reconvergence, ...) do not fail
    // the run, and a bare "0 violation(s)" reads as a clean design.
    const bool cautionsNotGating = !opts.strict && violations == 0 && cautions > 0;

    if (opts.quiet) {
        std::cout << "svlens cdc: " << violations << " violation(s), " << cautions << " caution(s), "
                  << result.convention_count() << " convention(s), " << result.info_count() << " info, "
                  << result.waived_count() << " waived";
        if (cautionsNotGating)
            std::cout << "; warning: " << cautions << " caution(s) not gating (exit 0; use --strict to gate CAUTIONs)";
        if (declaredWitnesses)
            std::cout << "; warning: " << declaredWitnesses << " declared crossing(s) with data-hold counterexamples";
        std::cout << "\n";
        return;
    }

    std::cout << "\n  === CDC Summary ===\n";
    std::cout << "  VIOLATION:  " << violations << "\n";
    std::cout << "  CAUTION:    " << cautions << "\n";
    std::cout << "  CONVENTION: " << result.convention_count() << "\n";
    std::cout << "  INFO:       " << result.info_count() << "\n";
    std::cout << "  WAIVED:     " << result.waived_count() << "\n";
    if (declaredWitnesses)
        std::cout << "  WARNING:    " << declaredWitnesses << " declared crossing(s) with data-hold counterexamples\n";
    if (cautionsNotGating)
        std::cout << "  WARNING:    " << cautions << " caution(s) not gating (exit 0; use --strict to gate CAUTIONs)\n";
    if (!opts.holdVcdDir.empty())
        std::cout << "  Data-hold waveforms: " << (fs::path(opts.holdVcdDir) / "hold-index.md").string() << "\n";
    std::cout << "\n  Reports written to: " << opts.outputDir << "/\n";
}

int runCdcWithInputs(slang::ast::Compilation& compilation, const CdcCliOptions& opts, const CdcInputs& inputs) {
    if (!prepareCdcOutputs(opts))
        return commoncli::kToolErrorExit;
    auto result = analyzeCdcCompilation(compilation, opts, inputs);
    if (!emitCdcReports(opts, result))
        return commoncli::kToolErrorExit;
    printCdcSummary(opts, result);
    size_t findings = static_cast<size_t>(result.violation_count());
    if (opts.strict)
        findings += static_cast<size_t>(result.caution_count());
    return commoncli::findingsExit(findings);
}

} // namespace cdccli
