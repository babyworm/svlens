#include "sv-cdccheck/report_generator.h"
#include "CommonCli.h"
#include "RtlContext.h"
#include "cdc_html_template.h"
#include "clock_rules.h"
#include "hold_waveform.h"
#include "logic_paths.h"
#include "port_input_groups.h"
#include <slang/ast/Expression.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <slang/ast/types/Type.h>
#include <slang/text/SourceManager.h>
#include <fstream>
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

namespace sv_cdccheck {

struct SvaSyncAssertion {
    std::string label; // cdc_<id>_<N>ff, N = the chain's stage count (sync_stages)
    std::string clock;
    std::string disable_condition;
    // When the asserted stages copy their prior stage: the synchronous resets
    // or clears inactive at the sampled edge. Empty for every edge.
    std::string antecedent;
    // first stage sampled on the prior clock, then the receiving stage
    std::vector<std::pair<std::string, std::string>> stage_pairs;
    size_t chain_stages = 0; // N; stage_pairs.size() + 1 stages are asserted
};

struct SvaFifoGrayAssertion {
    std::string label;
    std::string clock;
    std::string reset;
    std::string signal;
};

struct SvaFifoTransferAssertion {
    std::string label;
    std::string clock;
    std::string reset;
    std::string pointer;
    std::string valid;
    std::string ready;
};

struct SvaReqAckAssertion {
    std::string label;
    std::string clock;
    std::string reset;
    std::string request;
    std::string acknowledgment;
};

struct SvaReqAckDataAssertion {
    std::string label;
    std::string clock;
    std::string reset;
    std::string request;
    std::string acknowledgment;
    std::string data;
    bool src_to_dst = true;
};

struct ResetUsageRecord {
    size_t ff_count = 0;
    bool asynchronous = false;
    bool has_polarity = false;
    bool mixed_polarity = false;
    ResetSignal::Polarity polarity = ResetSignal::Polarity::ActiveLow;
    std::set<std::string> dest_domains;
    std::string driver_ff;
    std::string source_domain;
    std::optional<bool> driver_inverted;
    bool driver_polarity_known_for_all = true;
    bool driver_unresolved_or_mixed = false;
    std::set<std::string> conditional_mux_outputs;
    struct BranchFFs {
        std::map<std::pair<std::string, std::string>, std::optional<bool>> candidates;
        bool truncated = false;
    };
    std::map<std::string, std::array<BranchFFs, 2>> mux_branch_ffs;
    bool mux_trace_truncated = false;
};

static std::map<std::string, ResetUsageRecord> collectResetUsage(const AnalysisResult& result) {
    std::map<std::string, ResetUsageRecord> usage;
    for (const auto& ff : result.ff_nodes) {
        if (!ff->reset)
            continue;
        auto& record = usage[ff->reset->hier_path];
        ++record.ff_count;
        record.asynchronous |= ff->reset->is_async;
        if (record.has_polarity && record.polarity != ff->reset->polarity)
            record.mixed_polarity = true;
        record.polarity = ff->reset->polarity;
        record.has_polarity = true;
        if (ff->reset->driver_ff_path.empty() || ff->reset->source_domain.empty()) {
            record.driver_unresolved_or_mixed = true;
        } else if (record.driver_ff.empty()) {
            record.driver_ff = ff->reset->driver_ff_path;
            record.source_domain = ff->reset->source_domain;
        } else if (record.driver_ff != ff->reset->driver_ff_path || record.source_domain != ff->reset->source_domain) {
            record.driver_unresolved_or_mixed = true;
        }
        if (!ff->reset->driver_inverted) {
            record.driver_polarity_known_for_all = false;
        } else if (!record.driver_inverted) {
            record.driver_inverted = ff->reset->driver_inverted;
        } else if (record.driver_inverted != ff->reset->driver_inverted) {
            record.driver_unresolved_or_mixed = true;
        }
        if (ff->domain)
            record.dest_domains.insert(ff->domain->canonical_name);
    }

    if (result.clock_db.reset_mux_inputs.empty())
        return usage;

    std::unordered_map<std::string, std::vector<std::pair<std::string, bool>>> predecessors;
    auto addPredecessors = [&](const auto& edges, bool inverted) {
        for (const auto& [source, destinations] : edges) {
            for (const auto& dest : destinations)
                predecessors[dest].emplace_back(source, inverted);
        }
    };
    addPredecessors(result.clock_db.directed_aliases, false);
    addPredecessors(result.clock_db.reset_inversions, true);
    addPredecessors(result.clock_db.reset_selected_aliases, false);

    std::unordered_map<std::string, std::vector<std::string>> indexedFieldPredecessors;
    for (const auto& [source, destinations] : result.clock_db.reset_indexed_field_aliases) {
        for (const auto& dest : destinations)
            indexedFieldPredecessors[dest].push_back(source);
    }

    constexpr size_t kMaxResetRouteNodes = 4096;
    std::unordered_map<std::string, std::vector<const FFNode*>> ffByPath;
    for (const auto& ff : result.ff_nodes)
        ffByPath[ff->hier_path].push_back(ff.get());
    std::unordered_map<std::string, ResetUsageRecord::BranchFFs> branchCache;
    auto traceBranchFFs = [&](const std::string& start) -> const ResetUsageRecord::BranchFFs& {
        auto [cached, inserted] = branchCache.try_emplace(start);
        if (!inserted)
            return cached->second;
        std::vector<std::pair<std::string, bool>> pending{{start, false}};
        std::array<std::unordered_set<std::string>, 2> visited;
        while (!pending.empty() && visited[0].size() + visited[1].size() < kMaxResetRouteNodes) {
            auto [current, inverted] = std::move(pending.back());
            pending.pop_back();
            if (!visited[static_cast<size_t>(inverted)].insert(current).second)
                continue;
            if (auto drivers = ffByPath.find(current); drivers != ffByPath.end()) {
                for (const auto* ff : drivers->second) {
                    const auto key = std::pair{ff->hier_path, ff->domain ? ff->domain->canonical_name : std::string{}};
                    auto [candidate, firstPath] = cached->second.candidates.emplace(key, inverted);
                    if (!firstPath && candidate->second && *candidate->second != inverted)
                        candidate->second.reset();
                }
                continue;
            }
            if (auto mux = result.clock_db.reset_mux_inputs.find(current);
                mux != result.clock_db.reset_mux_inputs.end()) {
                if (mux->second.selected_input)
                    pending.emplace_back(*mux->second.selected_input ? mux->second.input1 : mux->second.input0,
                                         inverted);
                else {
                    pending.emplace_back(mux->second.input0, inverted);
                    pending.emplace_back(mux->second.input1, inverted);
                }
            }
            if (auto aliases = predecessors.find(current); aliases != predecessors.end()) {
                for (const auto& [source, edgeInverted] : aliases->second)
                    pending.emplace_back(source, inverted != edgeInverted);
            }
            if (current.ends_with(']')) {
                const auto bracket = current.rfind('[');
                if (bracket != std::string::npos) {
                    const auto base = current.substr(0, bracket);
                    if (auto fields = indexedFieldPredecessors.find(base); fields != indexedFieldPredecessors.end()) {
                        const auto suffix = current.substr(bracket);
                        for (const auto& source : fields->second)
                            pending.emplace_back(source + suffix, inverted);
                    }
                }
            }
        }
        cached->second.truncated = !pending.empty();
        return cached->second;
    };
    for (auto& [signal, record] : usage) {
        std::vector<std::string> pending{signal};
        std::unordered_set<std::string> visited;
        while (!pending.empty() && visited.size() < kMaxResetRouteNodes) {
            std::string current = std::move(pending.back());
            pending.pop_back();
            if (!visited.insert(current).second)
                continue;
            if (auto mux = result.clock_db.reset_mux_inputs.find(current);
                mux != result.clock_db.reset_mux_inputs.end()) {
                record.conditional_mux_outputs.insert(current);
                if (mux->second.selected_input)
                    pending.push_back(*mux->second.selected_input ? mux->second.input1 : mux->second.input0);
                else {
                    pending.push_back(mux->second.input0);
                    pending.push_back(mux->second.input1);
                }
            }
            if (auto aliases = predecessors.find(current); aliases != predecessors.end()) {
                for (const auto& [source, _] : aliases->second)
                    pending.push_back(source);
            }
            if (current.ends_with(']')) {
                const auto bracket = current.rfind('[');
                if (bracket != std::string::npos) {
                    const auto base = current.substr(0, bracket);
                    if (auto fields = indexedFieldPredecessors.find(base); fields != indexedFieldPredecessors.end()) {
                        const auto suffix = current.substr(bracket);
                        for (const auto& source : fields->second)
                            pending.push_back(source + suffix);
                    }
                }
            }
        }
        record.mux_trace_truncated = !pending.empty();
        for (const auto& output : record.conditional_mux_outputs) {
            const auto& mux = result.clock_db.reset_mux_inputs.at(output);
            auto& branches = record.mux_branch_ffs[output];
            if (!mux.selected_input || !*mux.selected_input)
                branches[0] = traceBranchFFs(mux.input0);
            if (!mux.selected_input || *mux.selected_input)
                branches[1] = traceBranchFFs(mux.input1);
            record.mux_trace_truncated |= branches[0].truncated || branches[1].truncated;
        }
    }
    return usage;
}

EndpointLocations::EndpointLocations(const AnalysisResult& result) : result_(result) {
    nodes_.reserve(result.ff_nodes.size());
    for (const auto& ff : result.ff_nodes) {
        auto& match = nodes_[ff->hier_path];
        if (!match.first)
            match.first = ff.get();
        match.last = ff.get();
    }
}

EndpointLocations::Match EndpointLocations::find(std::string_view path) const {
    const auto it = nodes_.find(path);
    return it == nodes_.end() ? Match{} : it->second;
}

slang::SourceLocation EndpointLocations::location(std::string_view path) const {
    // An output FF can also be a top port. Keep its original anchor.
    if (const auto* ff = find(path).first; ff && ff->location.valid())
        return ff->location;
    const auto* top = result_.top;
    if (!top || !path.starts_with(top->name))
        return {};
    const auto fullPath = path;
    path.remove_prefix(top->name.size());
    if (!path.starts_with('.'))
        return {};
    path.remove_prefix(1);
    // A selected port still refers to the port declaration. Never turn a
    // nested instance or a field with the same leaf name into a top port.
    const auto* port = top->body.findPort(path);
    if (!port && path.ends_with(']')) {
        const auto bracket = path.find('[');
        if (bracket != path.npos && path.find_first_not_of("0123456789-:[]", bracket) == path.npos)
            port = top->body.findPort(path.substr(0, bracket));
    }
    if (port)
        return port->location;
    // Resolve every component, including generate indices. A reset field
    // belongs to its declared struct type, even when the net is a typedef.
    const auto* symbol = clock_detail::resolveTarget({&top, 1}, fullPath).symbol;
    if (symbol && (symbol->isValue() || symbol->kind == slang::ast::SymbolKind::Port))
        return symbol->location;
    return {};
}

std::string EndpointLocations::format(slang::SourceLocation loc) const {
    const auto* manager = result_.sourceManager;
    if (!manager || !loc.valid())
        return {};
    const std::string file(manager->getFileName(loc));
    if (file.empty())
        return {};
    return commoncli::reportPath(file) + ":" + std::to_string(manager->getLineNumber(loc)) + ":" +
           std::to_string(manager->getColumnNumber(loc));
}

std::string EndpointLocations::describe(std::string_view path) const {
    return format(location(path));
}

static std::vector<slang::SourceLocation> possibleWrites(const FFNode& ff) {
    // These are possible assignment sites, including reset writes. They
    // cannot establish which branch a counterexample took.
    std::vector<slang::SourceLocation> seen;
    for (const auto* target : ff.targets) {
        if (!target)
            continue;
        const auto loc = target->sourceRange.start();
        if (loc.valid() && std::ranges::find(seen, loc) == seen.end())
            seen.push_back(loc);
    }
    return seen;
}

std::vector<slang::SourceLocation> EndpointLocations::writeSites(std::string_view path) const {
    const auto match = find(path);
    if (!match.first || match.first != match.last)
        return {};
    return possibleWrites(*match.first);
}

std::string EndpointLocations::writes(std::string_view path) const {
    std::string sites;
    for (const auto loc : writeSites(path)) {
        if (const auto site = format(loc); !site.empty()) {
            if (!sites.empty())
                sites += ", ";
            sites += site;
        }
    }
    return sites;
}

// Rebuild per report so all references stay local to the current analysis.
struct ReportIndex : EndpointLocations {
    const ClockDatabase& clocks;
    using EndpointLocations::find;
    std::unordered_map<const FFNode*, const FFNode*> next;

    explicit ReportIndex(const AnalysisResult& result, bool includeStages)
        : EndpointLocations(result), clocks(result.clock_db) {
        if (!includeStages)
            return;
        for (const auto& edge : result.edges) {
            if (!edge.source || !edge.dest || edge.has_comb_logic || edge.dest->domain != edge.source->domain)
                continue;
            auto [it, inserted] = next.emplace(edge.source, edge.dest);
            if (!inserted && it->second != edge.dest)
                it->second = nullptr; // Distinct successors make a chain ambiguous.
        }
    }

    const FFNode* unique(std::string_view path) const {
        const auto match = find(path);
        return match.first == match.last ? match.first : nullptr;
    }

    const FFNode* successor(const FFNode* ff) const {
        const auto it = next.find(ff);
        return it == next.end() ? nullptr : it->second;
    }
};

static std::vector<std::string> svaUniqueIds(const std::vector<CrossingReport>& crossings);
static std::optional<SvaSyncAssertion> svaSyncAssertion(const ReportIndex& index, const CrossingReport& crossing,
                                                        const std::string& safe_id);
static std::optional<SvaFifoGrayAssertion>
svaFifoGrayAssertion(const ReportIndex& index, const CrossingReport& crossing, const std::string& safe_id);
static std::optional<SvaFifoTransferAssertion>
svaFifoTransferAssertion(const ReportIndex& index, const CrossingReport& crossing, const std::string& safe_id);
static std::optional<SvaReqAckAssertion> svaReqAckAssertion(const ReportIndex& index, const CrossingReport& crossing,
                                                            const std::string& safe_id);
static std::optional<SvaReqAckDataAssertion> svaReqAckDataAssertion(const CrossingReport& crossing,
                                                                    const std::string& safe_id);

static const char* categoryToString(ViolationCategory cat) {
    switch (cat) {
        case ViolationCategory::Violation:  return "VIOLATION";
        case ViolationCategory::Caution:    return "CAUTION";
        case ViolationCategory::Convention: return "CONVENTION";
        case ViolationCategory::Info:       return "INFO";
        case ViolationCategory::Waived:     return "WAIVED";
    }
    return "UNKNOWN";
}

static const char* severityToString(Severity sev) {
    switch (sev) {
        case Severity::None:   return "none";
        case Severity::Info:   return "info";
        case Severity::Low:    return "low";
        case Severity::Medium: return "medium";
        case Severity::High:   return "high";
    }
    return "unknown";
}

const char* holdStatusToString(HoldCheck::Status status) {
    switch (status) {
    case HoldCheck::Status::Unproven:
        return "unproven";
    case HoldCheck::Status::Violated:
        return "violated";
    case HoldCheck::Status::Conditional:
        return "conditional";
    case HoldCheck::Status::Proven:
        return "proven";
    }
    return "unknown";
}

HoldProof holdProof(const HoldCheck& check) {
    if (check.status != HoldCheck::Status::Proven)
        return {};
    if (check.path_exclusion)
        return {"path_exclusion", "CDC path excluded"};
    if (check.mode_masked)
        return {"mode_masked", "Mode blocks the transfer"};
    if (check.receiver_invariant)
        return {"receiver_invariant", "Receiver keeps its reset value"};
    if (check.reset_masked)
        return {"reset_masked", "Reset-stable controls block the transfer"};
    if (check.reset_held)
        return {"reset_held", "Sender held in reset"};
    if (check.reset_invariant)
        return {"reset_invariant", "Sender keeps its reset value"};
    if (!check.invariant_bits.empty())
        return {"lane_invariant", "Only listed sender bits proven stable"};
    if (check.completion_invariant)
        return {"completion_invariant", "Sender stable after completion"};
    if (check.settled_invariant)
        return {"settled_invariant", "Sender stable after settling"};
    if (check.source_invariant)
        return {"source_invariant", "Sender stable in declared mode"};
    if (check.capture_interval)
        return {"capture_interval", "Capture interval proven"};
    return {"unspecified", "Proof scope unspecified"};
}

namespace {
struct HoldSummary {
    size_t checked = 0, direct = 0;
    std::map<std::string_view, size_t> statuses{{"proven", 0}, {"conditional", 0}, {"violated", 0}, {"unproven", 0}};
    struct Group {
        std::string_view label;
        size_t count = 0;
    };
    std::map<std::string_view, Group> proofs;

    explicit HoldSummary(const AnalysisResult& result) {
        for (const auto& row : result.crossings) {
            if (const auto& hold = row.hold_check) {
                ++checked;
                ++statuses[holdStatusToString(hold->status)];
                if (const auto proof = holdProof(*hold); !proof.kind.empty()) {
                    auto& group = proofs[proof.kind];
                    group.label = proof.label;
                    ++group.count;
                }
            } else if (row.direct_capture)
                ++direct;
        }
    }
};
} // namespace

// A retry can exhaust a different resource. More steps alone will not
// change that stop, even when the earlier step limit is still recorded.
static std::string limitAdvice(const auto& check, std::string_view extraAdvice = {}) {
    if (const auto& stop = check.resource_limit) {
        const std::string_view kind = stop->kind;
        if (kind == "depth")
            return "Raise --data-hold-depth to explore more clock-edge rounds.";
        if (kind == "bdd_nodes")
            return "Check --data-hold-bdd-nodes and the logic cone. Larger diagrams can use more memory.";
        if (kind == "variables")
            return "Reduce independent inputs or isolate the logic cone. The diagram variable limit is fixed.";
        return {};
    }
    if (const auto& step = check.step_limit) {
        if (step->budget >= step->max_steps)
            return "Raise --data-hold-max-steps for this search. Shared budgets still apply.";
        if (!extraAdvice.empty())
            return std::string(extraAdvice);
        return "Check --data-hold-max-steps and the number of transfers sharing this diagnostic.";
    }
    return {};
}

std::string holdLimitAdvice(const HoldCheck& check) {
    if (check.direct_diagnostic)
        return limitAdvice(check);
    if (check.focused_retry)
        return limitAdvice(check, "Check --data-hold-extra-steps and the number of checks sharing this destination.");
    return limitAdvice(check, "Use --data-hold-extra-steps with --data-hold-focus and the exact destination FF path "
                              "to retry this receiver.");
}

static std::string holdLimitAdvice(const HoldCheck::Periodic& check) {
    return limitAdvice(check);
}

static void writeHoldLimits(std::ostream& out, const auto& check, const char* prefix) {
    if constexpr (requires { check.focused_retry; }) {
        if (const auto& retry = check.focused_retry)
            out << prefix << "Focused data-hold retry with " << retry->budget << " steps per check (previously "
                << retry->previous_budget << "). Checks at this destination sharing extra steps: " << retry->rows
                << ".\n";
    }
    const auto progress = [&](std::string_view phase, size_t tracked, std::optional<size_t> peak) {
        out << " Tracked register bits: " << tracked << ".";
        if (peak) {
            if (phase == "initial_state_reachability" || phase == "fanout_sensitivity")
                out << " Startup replay depth: " << *peak << ".";
            else {
                out << " Peak rounds: " << *peak << ".";
                if (!*peak)
                    out << " No target set built.";
            }
        }
        out << "\n";
    };
    if (const auto& stop = check.clock_replay) {
        out << prefix << "Clock replay blocked after " << stop->candidate_rounds << " candidate rounds. Tracked "
            << stop->tracked_bits << " register bits.";
        const auto describe = [&](const HoldCheck::ClockReplay::SamplingClock& clock) {
            out << " " << clock.reg << " uses ";
            if (!clock.pin.empty())
                out << clock.event << " " << clock.pin << ", effective edge ";
            out << clock.edge << ".";
        };
        describe(stop->sampling);
        if (!stop->related.reg.empty())
            describe(stop->related);
        if (!stop->driver_register.empty()) {
            out << " Clock driver " << stop->driver_register;
            if (!stop->driver_clock.empty())
                out << " uses " << stop->driver_event << " " << stop->driver_clock;
            out << ".";
        }
        if (stop->folded_gates)
            out << " Folded clock gates: " << stop->folded_gates << ".";
        out << "\n";
        if (const auto& cycle = stop->cycle)
            out << prefix << "  After " << cycle->reset << " (active " << cycle->reset_active << ") releases, "
                << cycle->state_bits << " divider bits repeat from parent edge " << cycle->start << " every "
                << cycle->period << " parent edges without the requested edge.\n";
        for (const auto& pin : stop->driver_inputs) {
            out << prefix << "  " << pin.role << " " << pin.signal;
            if (!pin.event.empty())
                out << " (" << pin.event << (pin.clock.empty() ? "" : " " + pin.clock) << ")";
            out << "\n";
        }
        if (stop->driver_inputs_incomplete)
            out << prefix << "  Only part of the clock driver inputs could be listed.\n";
    }
    if (const auto& limit = check.step_limit) {
        out << prefix << "Stopped during " << limit->phase << " after " << limit->spent << " of " << limit->budget
            << " steps. The next operation requested " << limit->requested << " steps with "
            << limit->budget - limit->spent << " remaining. Step cap: " << limit->max_steps << ".";
        progress(limit->phase, limit->tracked_bits, limit->peak_rings);
    }
    if (const auto& limit = check.resource_limit) {
        out << prefix << (check.step_limit ? "A retry stopped during " : "Search stopped during ") << limit->phase
            << " at the " << limit->kind << " limit of " << limit->limit << " after " << limit->spent << " of "
            << limit->budget << " steps.";
        progress(limit->phase, limit->tracked_bits, limit->peak_rings);
    }
    if (const auto advice = holdLimitAdvice(check); !advice.empty())
        out << prefix << advice << "\n";
}

// Keep the exact period ratio even when a report has low stream precision.
static std::string periodText(double ns) {
    char buffer[32];
    const auto result = std::to_chars(std::begin(buffer), std::end(buffer), ns);
    return {buffer, result.ptr};
}

static void writeHoldEvidence(std::ostream& out, const HoldCheck& hold, const char* prefix, const char* indent,
                              const auto& escape) {
    if (const auto& pulse = hold.arrival_probe) {
        out << prefix << "Arrival probe (Boolean model only, data-hold unproven)\n"
            << indent << "Raise " << escape(pulse->trigger) << " at inputs";
        for (auto pin : pulse->order)
            out << " @" << pin;
        out << ". " << escape(pulse->dest_bit) << " D = " << pulse->d << ".\n"
            << indent << escape(pulse->expression) << "\n";
        for (const auto& input : pulse->fixed_inputs)
            out << indent << escape(input.signal) << "=" << int(input.value) << "\n";
        if (!pulse->flipped_d.empty())
            out << indent << "Flipping only " << escape(pulse->source_bit) << " gives D = " << pulse->flipped_d
                << ".\n";
        out << indent << "Verify the synthesized fanout, launch conditions and actual delays.\n";
    }
    const auto& fan = hold.fanout_check;
    if (fan) {
        out << prefix << "Fanout Sensitivity\n"
            << prefix << "For the transition from " << escape(fan->source) << " through " << escape(fan->stage)
            << ", assume " << escape(fan->delayed_sampler) << "=" << int(fan->delayedValue()) << " and "
            << escape(fan->other_sampler) << "=" << int(fan->otherValue()) << " at edge " << fan->split_edge << ".\n"
            << prefix
            << "This data-hold failure disappears when both samplers take the old value or both take the new value.\n";
    } else if (hold.initial_state_reachability)
        out << prefix << "Initial State Reachability\n";
    if (const auto* reach = fan ? &fan->startup : hold.initial_state_reachability.get()) {
        const auto values = [&](const char* label, const std::vector<std::string>& items) {
            out << prefix << label << ": ";
            if (items.empty())
                out << "none";
            for (size_t i = 0; i < items.size(); ++i)
                out << (i ? ", " : "") << escape(items[i]);
            out << "\n";
        };
        values("Power-up", reach->power_up);
        values("Reset inputs", reach->reset_inputs);
        values("Reset edges", reach->reset_edges);
        values("Release state", reach->release_state);
    }
    for (const auto& condition : fan ? fan->assumptions : hold.assumptions)
        out << prefix << "Assumed: " << escape(condition) << "\n";
    if (const auto& wave = hold.waveform; wave && !wave->file.empty()) {
        out << prefix << "VCD: " << escape(wave->file) << " (";
        if (wave->change_step)
            out << "source change at step " << wave->change_step << ", ";
        out << "capture at step " << wave->steps.size() << ", 10 ticks per step)\n";
    }
    if (const auto& d = hold.divider_replay) {
        out << prefix << "Divider replay from " << escape(d->reset) << "=" << d->reset_active << " to "
            << d->generated_event << " " << escape(d->generated_clock) << " on " << d->parent_event << " "
            << escape(d->parent_clock) << ".\n";
        if (const auto& release = d->release)
            out << indent << escape(release->reg) << " releases after parent edge " << release->parent_edge << ".\n";
        for (const auto& tick : d->ticks)
            out << indent << "Step " << tick.step << " needs " << tick.parent_edges << " parent edge(s).\n";
    }
    const auto& trace = fan ? fan->trace : hold.trace;
    if (!trace.empty()) {
        const auto* label =
            hold.status == HoldCheck::Status::Conditional ? "Conditional counterexample" : "Counterexample";
        out << prefix << (fan ? "Sensitivity trace" : label) << ":\n";
    }
    for (size_t i = 0; i < trace.size(); ++i)
        out << indent << i + 1 << ". " << escape(trace[i]) << "\n";
    if (const auto& p = hold.periodic) {
        out << prefix << "Periodic data-hold (diagnostic only)";
        if (p->original_order_possible)
            out << " at " << periodText(p->source_period_ns) << " ns / " << periodText(p->dest_period_ns) << " ns";
        out << ": " << p->status << ". " << escape(p->reason) << "\n";
        writeHoldLimits(out, *p, prefix);
        if (p->original_order_possible)
            out << prefix << "Original edge order " << p->original_edges
                << (*p->original_order_possible ? " fits" : " cannot occur at") << " these periods.\n";
        for (const auto& condition : p->assumptions)
            out << prefix << "Assumed: " << escape(condition) << "\n";
        if (const auto& wave = p->waveform; wave && !wave->file.empty())
            out << prefix << "Periodic VCD: " << escape(wave->file) << "\n";
        if (!p->trace.empty())
            out << prefix << "Periodic counterexample " << p->edges << ":\n";
        for (size_t i = 0; i < p->trace.size(); ++i)
            out << indent << i + 1 << ". " << escape(p->trace[i]) << "\n";
    }
}

static const char* syncTypeToString(SyncType st) {
    switch (st) {
    case SyncType::None:
        return "none";
    case SyncType::TwoFF:
        return "two_ff";
    case SyncType::ThreeFF:
        return "three_ff";
    case SyncType::GrayCode:
        return "gray_code";
    case SyncType::Handshake:
        return "handshake";
    case SyncType::AsyncFIFO:
        return "async_fifo";
    case SyncType::MuxSync:
        return "mux_sync";
    case SyncType::PulseSync:
        return "pulse_sync";
    case SyncType::JohnsonCounter:
        return "johnson_counter";
    case SyncType::SyncCell:
        return "sync_cell";
    case SyncType::Multirail:
        return "multirail";
    case SyncType::DiffPair:
        return "diff_pair";
    case SyncType::NFF:
        return "n_ff";
    }
    return "unknown";
}

const char* ReportGenerator::syncTypeName(SyncType type) {
    return syncTypeToString(type);
}

static const char* relationshipToString(DomainRelationship::Type rel) {
    switch (rel) {
        case DomainRelationship::Type::Asynchronous: return "asynchronous";
        case DomainRelationship::Type::SameSource: return "same_source";
        case DomainRelationship::Type::Divided: return "divided";
        case DomainRelationship::Type::PhysicallyExclusive: return "physically_exclusive";
        case DomainRelationship::Type::LogicallyExclusive: return "logically_exclusive";
    }
    return "unknown";
}

int AnalysisResult::violation_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Violation) count++;
    return count;
}

int AnalysisResult::caution_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Caution) count++;
    return count;
}

int AnalysisResult::info_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Info) count++;
    return count;
}

int AnalysisResult::waived_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Waived) count++;
    return count;
}

int AnalysisResult::convention_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Convention) count++;
    return count;
}

ClockSource* ClockDatabase::addSource(std::unique_ptr<ClockSource> src) {
    auto* ptr = src.get();
    sources.push_back(std::move(src));
    return ptr;
}

ClockNet* ClockDatabase::addNet(std::unique_ptr<ClockNet> net) {
    auto* ptr = net.get();
    net_by_path[net->hier_path] = ptr;
    // Link net to its domain if one exists
    if (net->source) {
        auto* dom = findOrCreateDomain(net->source, net->edge);
        dom->nets.push_back(ptr);
    }
    nets.push_back(std::move(net));
    return ptr;
}

ClockDomain* ClockDatabase::findOrCreateDomain(ClockSource* source, Edge edge) {
    for (auto& d : domains) {
        if (d->source == source && d->edge == edge)
            return d.get();
    }
    auto dom = std::make_unique<ClockDomain>();
    dom->source = source;
    dom->edge = edge;

    // Build a unique canonical name: prefer source->id if name collides
    std::string cname = source->name;
    if (domain_by_name.count(cname) > 0) {
        cname = source->id.empty() ? (source->name + "_" + std::to_string(domains.size())) : source->id;
    }
    dom->canonical_name = cname;

    auto* ptr = dom.get();
    domain_by_name[cname] = ptr;
    domains.push_back(std::move(dom));
    return ptr;
}

ClockDomain* ClockDatabase::domainForSignal(const std::string& hier_path) const {
    auto it = net_by_path.find(hier_path);
    if (it == net_by_path.end()) return nullptr;
    auto* net = it->second;
    // Find matching domain
    for (auto& d : domains) {
        if (d->source == net->source && d->edge == net->edge)
            return d.get();
    }
    return nullptr;
}

std::unordered_map<std::string, ClockSource*> ClockDatabase::constraintSources() const {
    // Clock names in constraints occupy a separate namespace from RTL ports.
    // Fall back to a unique design clock only when no declaration owns the name.
    std::unordered_map<std::string, ClockSource*> declared, fallback;
    for (const auto& source : sources) {
        const auto kind = source->declaration;
        auto& names =
            kind == ClockSource::Declaration::Sdc || kind == ClockSource::Declaration::Sgdc ? declared : fallback;
        auto [it, inserted] = names.emplace(source->name, source.get());
        if (!inserted)
            it->second = nullptr;
    }
    declared.merge(fallback);
    return declared;
}

bool ClockDatabase::sameCaptureDomain(const ClockDomain& a, const ClockDomain& b) const {
    if (a.isSameDomain(b))
        return true;
    // SGDC can group physically distinct clocks. Keep crossings visible
    // when sampling edges, waveforms, periods or declared relations differ.
    const auto* from = a.source;
    const auto* to = b.source;
    return from && to && !from->sgdc_domain.empty() && from->sgdc_domain == to->sgdc_domain &&
           from->period_ns == to->period_ns && from->sgdc_edges == to->sgdc_edges && a.edge == b.edge &&
           relationshipBetween(&a, &b) == DomainRelationship::Type::SameSource;
}

bool ClockDatabase::isAsynchronous(const ClockDomain* a, const ClockDomain* b) const {
    if (!a || !b) return true; // unknown -> conservative
    if (a->source == b->source) return false; // same source

    if (auto rel = relationshipBetween(a, b))
        return *rel == DomainRelationship::Type::Asynchronous;
    return true; // no relationship found -> assume async
}

std::optional<DomainRelationship::Type> ClockDatabase::relationshipBetween(const ClockDomain* a,
                                                                           const ClockDomain* b) const {
    if (!a || !b)
        return std::nullopt;
    if (a->source == b->source)
        return DomainRelationship::Type::SameSource;

    // Keep conflicting declarations for Setup_constraint, but never let
    // an exclusive group hide an explicit asynchronous crossing.
    std::optional<DomainRelationship::Type> match;
    for (const auto& rel : relationships) {
        if ((rel.a == a->source && rel.b == b->source) ||
            (rel.a == b->source && rel.b == a->source)) {
            // Explicit YAML relationships precede any inferred fallback.
            if (rel.inferred)
                return match.value_or(rel.relationship);
            if (rel.relationship == DomainRelationship::Type::Asynchronous)
                return rel.relationship;
            if (!match)
                match = rel.relationship;
        }
    }
    return match;
}

bool ClockDatabase::isSdcDeclaredRelationship(const ClockDomain* a, const ClockDomain* b) const {
    if (!a || !b) return false;
    for (auto& rel : relationships) {
        if ((rel.a == a->source && rel.b == b->source) ||
            (rel.a == b->source && rel.b == a->source)) {
            return rel.sdc_declared;
        }
    }
    return false;
}

ReportGenerator::ReportGenerator(const AnalysisResult& result, bool includeSvaIds)
    : result_(result), includeSvaIds_(includeSvaIds) {}

std::string ReportGenerator::relationshipFor(const CrossingReport& crossing) const {
    return result_.clock_db.relationshipFor(crossing);
}

bool ClockDatabase::isDividedCaution(const CrossingReport& c) const {
    const auto category = c.waiver ? c.waiver->original_category : c.category;
    return category == ViolationCategory::Caution && c.source_domain && c.dest_domain &&
           relationshipFor(c) == "divided";
}

std::string ClockDatabase::relationshipFor(const CrossingReport& crossing) const {
    if (!crossing.relationship.empty())
        return crossing.relationship;
    // Records built outside the pair detector (reset, req/ack, clock-mux rules)
    // still get a value: the domain-pair relationship when both ends are known.
    if (!crossing.source_domain || !crossing.dest_domain)
        return "not_applicable";
    if (auto relationship = relationshipBetween(crossing.source_domain, crossing.dest_domain))
        return relationshipToString(*relationship);
    return "asynchronous";
}

std::string ReportGenerator::jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char ch : s) {
        switch (ch) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (ch < 0x20) {
                    // Control character: \uXXXX
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", ch);
                    out += buf;
                } else {
                    out += static_cast<char>(ch);
                }
                break;
        }
    }
    return out;
}

static std::string waiverSummary(const WaiverRecord& waiver) {
    if (waiver.inline_comment)
        return "source comment (// svlens: waive)";
    std::string text = waiver.id;
    if (!waiver.reason.empty())
        text += ": " + waiver.reason;
    std::string extra = waiver.owner;
    if (!waiver.date.empty())
        extra += (extra.empty() ? "" : ", ") + waiver.date;
    if (!extra.empty())
        text += " (" + extra + ")";
    return text;
}

static std::string declarationSummary(const DeclarationRecord& declaration) {
    std::string text = declaration.id + " (" + declaration.kind + ")";
    if (!declaration.reason.empty())
        text += ": " + declaration.reason;
    std::string extra = declaration.owner;
    if (!declaration.date.empty())
        extra += (extra.empty() ? "" : ", ") + declaration.date;
    if (!extra.empty())
        text += " (" + extra + ")";
    return text;
}

// Crossings folded by source signal, for triage: one downstream explosion
// (e.g. an async FIFO storage flop re-crossing into thousands of sinks)
// reads as one group instead of thousands of rows. This is a count index
// over crossings[] only -- classification, exit code and the crossing rows
// themselves are unchanged, and every category count sums to `summary`.
struct SourceGroup {
    std::string source;
    size_t violations = 0;
    size_t cautions = 0;
    size_t conventions = 0;
    size_t info = 0;
    size_t waived = 0;
    [[nodiscard]] size_t total() const { return violations + cautions + conventions + info + waived; }
    [[nodiscard]] bool hasFindings() const { return violations + cautions + conventions > 0; }
};

static std::vector<SourceGroup> collectSourceGroups(const AnalysisResult& result) {
    std::vector<SourceGroup> groups;
    std::unordered_map<std::string_view, size_t> bySource;
    bySource.reserve(result.crossings.size());
    for (const auto& c : result.crossings) {
        auto [it, inserted] = bySource.try_emplace(c.source_signal, groups.size());
        if (inserted)
            groups.push_back(SourceGroup{c.source_signal});
        auto& group = groups[it->second];
        switch (c.category) {
        case ViolationCategory::Violation:
            ++group.violations;
            break;
        case ViolationCategory::Caution:
            ++group.cautions;
            break;
        case ViolationCategory::Convention:
            ++group.conventions;
            break;
        case ViolationCategory::Info:
            ++group.info;
            break;
        case ViolationCategory::Waived:
            ++group.waived;
            break;
        }
    }
    // Worst first, so the head of the list is the triage order; the source
    // name breaks ties to keep the report deterministic.
    std::sort(groups.begin(), groups.end(), [](const SourceGroup& a, const SourceGroup& b) {
        return std::tie(b.violations, b.cautions, b.conventions, b.info, b.waived, a.source) <
               std::tie(a.violations, a.cautions, a.conventions, a.info, a.waived, b.source);
    });
    return groups;
}

void ReportGenerator::writeFindingsBySource(std::ostream& out, bool includeCautions, std::string_view indent) const {
    for (const auto& group : collectSourceGroups(result_)) {
        if (!group.violations && !(includeCautions && group.cautions))
            continue;
        out << indent << "SOURCE " << group.source << " VIOLATION=" << group.violations;
        if (includeCautions)
            out << " CAUTION=" << group.cautions;
        out << "\n";
    }
}

static bool finishWrite(std::ofstream& out) {
    out.flush();
    return out.good();
}

namespace {
struct DividedPair {
    const CrossingReport* example;
    size_t cautions;
};

std::vector<DividedPair> dividedPairs(const AnalysisResult& result) {
    std::map<std::array<std::string_view, 4>, DividedPair> groups;
    for (const auto& c : result.crossings) {
        if (c.category != ViolationCategory::Caution || !result.clock_db.isDividedCaution(c))
            continue;
        auto& group = groups[{c.source_domain->canonical_name, c.dest_domain->canonical_name,
                              edgeName(c.source_domain->edge), edgeName(c.dest_domain->edge)}];
        group.example = &c;
        ++group.cautions;
    }
    std::vector<DividedPair> pairs;
    for (const auto& [_, group] : groups)
        pairs.push_back(group);
    std::stable_sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) { return a.cautions > b.cautions; });
    return pairs;
}

const char* mcpReference(std::optional<bool> start) {
    return !start ? "unspecified" : *start ? "start" : "end";
}

// Describe what STA needs to resolve. Even a fully specified exception
// supplies neither measured delays nor a proof of capture enable behavior.
const CrossingReport::DynamicPhase* dynamicPhase(const CrossingReport& c) {
    if (c.rule != "Ac_cdc01" || c.sync_type != SyncType::None || c.relationship != "asynchronous" ||
        c.category != ViolationCategory::Violation || c.sync_stages || c.fifo_structure || c.fifo_transfer_contract ||
        c.reqack_data_contract || !c.lane_evidence.empty())
        return nullptr;
    return c.dynamic_phase.get();
}

std::string phaseReason(const CrossingReport& c) {
    const auto* phase = dynamicPhase(c);
    if (!phase)
        return {};
    std::string reason = " Both clocks trace to " + phase->root + " through live phase selection.";
    auto describe = [&](const char* side, const PhaseControls& controls) {
        if (!controls)
            return;
        reason += side;
        for (const auto& control : *controls) {
            if (&control != &controls->front())
                reason += ", ";
            reason += control.signal;
            if (!control.clock_root.empty())
                reason += " (clocked from " + control.clock_root + ")";
        }
        reason += ".";
    };
    if (phase->source_controls == phase->dest_controls)
        describe(" Both phases depend on ", phase->source_controls);
    else {
        describe(" Launch phase depends on ", phase->source_controls);
        describe(" Capture phase depends on ", phase->dest_controls);
    }
    if (phase->opposite_edges)
        reason += *phase->opposite_edges ? " With stable controls the nominal root edges are opposite."
                                         : " With stable controls the nominal root edges match.";
    else
        reason += " The steady root edge relationship is unresolved.";
    return reason + " Check extra sampling edges during mode changes and data stability at capture.";
}

std::vector<std::string_view> timingReview(const CrossingReport& c, const ClockDatabase& db) {
    std::vector<std::string_view> review;
    if (dynamicPhase(c))
        review.push_back("dynamic_phase");
    if (db.isDividedCaution(c))
        review.push_back(c.clock_phase ? "phase_declared" : "phase_missing");
    if (c.sdc_multicycle_ambiguous)
        review.push_back("mcp_ambiguous");
    else if (!c.sdc_multicycle_setup_cycles && !c.sdc_multicycle_hold_cycles)
        return review;
    else if (!c.sdc_multicycle_hold_cycles)
        review.push_back("mcp_setup_only");
    else if (!c.sdc_multicycle_setup_cycles)
        review.push_back("mcp_hold_only");
    else if (!c.sdc_multicycle_setup_start || !c.sdc_multicycle_hold_start)
        review.push_back("mcp_reference_unspecified");
    else if (c.sdc_multicycle_setup_start != c.sdc_multicycle_hold_start)
        review.push_back("mcp_mixed_references");
    else
        review.push_back("mcp_check_edges");
    if (c.relationship == "asynchronous")
        review.push_back("mcp_asynchronous");
    if (c.sdc_false_path)
        review.push_back("mcp_false_path_overlap");
    if (c.sdc_max_delay_constraint_ns || c.sdc_max_delay_ambiguous)
        review.push_back("mcp_max_delay_overlap");
    return review;
}

void writePhase(std::ostream& out, const ClockPhase& p) {
    auto quote = [](const std::string& text) { return "\"" + ReportGenerator::jsonEscape(text) + "\""; };
    out << "{\"id\": " << quote(p.id) << ", \"source_domain\": " << quote(p.source_domain)
        << ", \"dest_domain\": " << quote(p.dest_domain) << ", \"source_edge\": " << quote(p.source_edge)
        << ", \"dest_edge\": " << quote(p.dest_edge) << ", \"offset_ps\": " << p.offset_ps
        << ", \"reason\": " << quote(p.reason) << ", \"owner\": " << quote(p.owner) << ", \"date\": " << quote(p.date)
        << "}";
}
} // namespace

// Keep aliases in the reports only. The verifier counts FFs in these
// groups and waivers still target the actual capture endpoint.
struct ReceiverOutputs {
    std::unordered_map<std::string_view, std::vector<const std::string*>> names;

    explicit ReceiverOutputs(const AnalysisResult& result) {
        if (result.structural)
            for (const auto& p : result.structural->ports)
                if (!p.input && !p.driver_aliases.empty())
                    names[p.driver_aliases.front()].push_back(&p.port);
    }

    std::vector<const std::string*> forGroup(const CrossingReport& c) const {
        std::vector<const std::string*> outputs;
        if (names.empty() || (c.rule != "Port_input" && (c.rule != "Reset_release" || c.source_domain)))
            return outputs;
        for (const auto& pin : c.path)
            if (auto it = names.find(pin); it != names.end())
                outputs.insert(outputs.end(), it->second.begin(), it->second.end());
        return outputs;
    }
};

bool ReportGenerator::generateMarkdown(const std::filesystem::path& output_path) const {
    const ReceiverOutputs receiverOutputs(result_);
    // Escape pipe characters that would break markdown table cells
    auto mdEscape = [](const std::string& s) -> std::string {
        std::string out;
        for (char c : s) {
            if (c == '|') out += "\\|";
            else out += c;
        }
        return out;
    };

    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    out << "# CDC Analysis Report\n\n";
    out << "## Summary\n\n";
    out << "| Category | Count |\n";
    out << "|----------|-------|\n";
    out << "| VIOLATION | " << result_.violation_count() << " |\n";
    out << "| CAUTION | " << result_.caution_count() << " |\n";
    out << "| CONVENTION | " << result_.convention_count() << " |\n";
    out << "| INFO | " << result_.info_count() << " |\n";
    out << "| WAIVED | " << result_.waived_count() << " |\n\n";

    if (const HoldSummary holds(result_); holds.checked || holds.direct) {
        out << "## Data-hold evidence\n\n"
            << "Counted " << holds.checked << " crossing rows with a check. "
            << "Only a capture interval proof tests stability over the pre-capture interval. "
               "Review structural warnings and assumptions separately.\n\n"
            << "| Result | Rows |\n|--------|-----:|\n";
        for (const auto& [kind, group] : holds.proofs)
            out << "| " << group.label << " | " << group.count << " |\n";
        for (const auto& [status, count] : holds.statuses)
            if (status != "proven" && count)
                out << "| " << status << " | " << count << " |\n";
        if (holds.direct)
            out << "| Direct capture without a check | " << holds.direct << " |\n";
        out << "\n";
    }

    if (!result_.clock_db.clock_case_analysis.empty()) {
        out << "## Assumed clock mode\n\nThese signal levels must remain stable during operation. "
               "Switching between modes is unchecked.\n\n";
        for (const auto& [name, high] : result_.clock_db.clock_case_analysis)
            out << "- `" << name << " = " << int(high) << "`\n";
        out << "\n";
    }

    if (const auto& db = result_.clock_db; !db.sgdc_resets.empty()) {
        out << "## SGDC reset declarations\n\nThese are requested reset levels, not proof of synchronized release.\n\n";
        for (const auto& [path, high] : std::map<std::string, bool>(db.sgdc_resets.begin(), db.sgdc_resets.end()))
            out << "- `" << path << "` active " << int(high)
                << (db.sgdc_reset_sync.at(path) ? " (synchronous)" : " (asynchronous)") << "\n";
        out << "\n";
    }

    // Findings folded by source signal (see collectSourceGroups): the
    // table is a triage index, not a filter -- every crossing is still
    // listed under Crossings below. Omitted when nothing needs review.
    const auto sourceGroups = collectSourceGroups(result_);
    const size_t findingGroups = static_cast<size_t>(
        std::count_if(sourceGroups.begin(), sourceGroups.end(), [](const SourceGroup& g) { return g.hasFindings(); }));
    if (findingGroups > 0) {
        constexpr size_t kMaxListedGroups = 20;
        const size_t listed = std::min(findingGroups, kMaxListedGroups);
        out << "## Findings by Source\n\n";
        out << "Crossings grouped by source signal, worst first. Counts only: "
               "grouping does not change any classification, and every crossing "
               "is still listed below";
        if (listed < findingGroups)
            out << ". Showing the top " << listed << " of " << findingGroups
                << " source(s) with findings; `cdc_report.json` `source_groups` lists them all";
        out << ".\n\n";
        out << "| Source | VIOLATION | CAUTION | CONVENTION |\n";
        out << "|--------|-----------|---------|------------|\n";
        for (size_t i = 0; i < listed; ++i) {
            const auto& g = sourceGroups[i];
            out << "| " << mdEscape(g.source) << " | " << g.violations << " | " << g.cautions << " | " << g.conventions
                << " |\n";
        }
        out << "\n";
    }

    // Count FFs per domain
    std::unordered_map<std::string, int> ff_per_domain;
    for (auto& ff : result_.ff_nodes) {
        if (ff->domain)
            ff_per_domain[ff->domain->canonical_name]++;
    }

    out << "## Clock Domains\n\n";
    out << "| Domain | Source | Type | Edge | FFs |\n";
    out << "|--------|--------|------|------|-----|\n";
    for (auto& d : result_.clock_db.domains) {
        out << "| " << mdEscape(d->canonical_name)
            << " | " << mdEscape(d->source->name)
            << " | ";
        switch (d->source->type) {
            case ClockSource::Type::Primary: out << "primary"; break;
            case ClockSource::Type::Generated: out << "generated"; break;
            case ClockSource::Type::Virtual: out << "virtual"; break;
            case ClockSource::Type::AutoDetected: out << "auto"; break;
        }
        int ff_count = 0;
        auto it = ff_per_domain.find(d->canonical_name);
        if (it != ff_per_domain.end()) ff_count = it->second;
        out << " | " << (d->edge == Edge::Posedge ? "posedge" : "negedge")
            << " | " << ff_count
            << " |\n";
    }

    const auto pairs = dividedPairs(result_);
    if (!pairs.empty()) {
        out << "\n## Divided Clock Review\n\n"
               "Verify the launch and capture waveforms, enable alignment, setup and hold in STA. "
               "Offsets are declared capture minus launch times. All counts are open CAUTIONs.\n\n"
               "| Launch | Capture | CAUTIONs | Phase ID | Offset (ps) |\n"
               "|--------|---------|----------|----------|-------------|\n";
        for (const auto& [row, count] : pairs) {
            out << "| " << mdEscape(row->source_domain->canonical_name) << " " << edgeName(row->source_domain->edge)
                << " | " << mdEscape(row->dest_domain->canonical_name) << " " << edgeName(row->dest_domain->edge)
                << " | " << count << " | ";
            if (row->clock_phase)
                out << mdEscape(row->clock_phase->id) << " | " << row->clock_phase->offset_ps;
            else
                out << "undeclared | unknown";
            out << " |\n";
        }
    }
    out << "\n## Crossings\n\n";
    const PortInputGroups inputs(result_);
    const EndpointLocations locations(result_);
    auto writeCrossing = [&](const CrossingReport& c, bool nested) {
        const bool summary = nested && c.rule == "Port_input";
        out << (nested ? "#### " : "### ") << c.id << ": ";
        if (summary) {
            out << "Port_input";
        } else if (c.delivery_check) {
            out << "Data " << c.relationship << " " << mdEscape(c.delivery_check->name);
        } else if (c.source_domain && c.dest_domain) {
            out << c.source_domain->canonical_name << " -> " << c.dest_domain->canonical_name;
        } else {
            // Single-clock findings (e.g. Ac_cdc05 clock mux) have no source domain.
            const ClockDomain* domain = c.dest_domain ? c.dest_domain : c.source_domain;
            out << (c.rule.empty() ? std::string() : c.rule + " on ")
                << (domain ? domain->canonical_name : std::string("unknown domain"));
        }
        out << "\n";
        if (!nested) {
            out << "- Category: " << categoryToString(c.category);
            if (!c.rule.empty())
                out << " (" << c.rule << ")";
            out << "\n";
        }
        if (c.waiver) {
            // The former id already starts with its category (VIOLATION-1).
            out << "- Waived by: " << mdEscape(waiverSummary(*c.waiver)) << "; was "
                << (c.waiver->original_id.empty() ? categoryToString(c.waiver->original_category)
                                                  : c.waiver->original_id)
                << "\n";
        }
        if (c.declaration) {
            out << "- Declared by: " << mdEscape(declarationSummary(*c.declaration)) << "; was "
                << (c.declaration->original_id.empty() ? categoryToString(c.declaration->original_category)
                                                       : c.declaration->original_id)
                << "; downgraded on the designer's declaration, not structural evidence\n";
        }
        if (!nested)
            out << "- Source: " << mdEscape(c.source_signal) << "\n";
        out << (summary ? "- Representative: " : "- Dest: ") << mdEscape(c.dest_signal) << "\n";
        const auto endpoint = [&](const char* role, const std::string& signal) {
            if (const auto loc = locations.describe(signal); !loc.empty())
                out << "- " << role << " location: " << mdEscape(loc) << "\n";
            if (const auto sites = locations.writes(signal); !sites.empty())
                out << "- " << role << " writes: " << mdEscape(sites) << "\n";
        };
        endpoint("Source", c.source_signal);
        endpoint(summary ? "Representative" : "Destination", c.dest_signal);
        if (!c.path.empty()) {
            out << (summary ? "- Receivers: " : "- Path: ");
            for (size_t i = 0; i < c.path.size(); i++) {
                out << mdEscape(c.path[i]);
                if (i + 1 < c.path.size())
                    out << (summary ? ", " : " -> ");
            }
            out << "\n";
        }
        for (const auto* port : receiverOutputs.forGroup(c))
            out << "- Receiver output alias: " << mdEscape(*port) << "\n";
        if (!c.delivery_check && (!nested || c.sync_type != SyncType::None)) {
            out << "- Synchronizer: ";
            if (c.sync_type == SyncType::None)
                out << "none recognized";
            else if (c.sync_stages)
                out << syncTypeToString(c.sync_type) << " (recognized, " << *c.sync_stages << " stages)";
            else
                out << syncTypeToString(c.sync_type) << " (recognized)";
            out << "\n";
        }
        if (c.direct_capture)
            out << "- Direct capture on each passed edge with asynchronous controls inactive.\n";
        if (const auto& d = c.delivery_check) {
            const bool returning = d->property == DeliveryCheck::Property::Return;
            const bool source = !d->source_offer.empty();
            out << "- Data " << c.relationship << " for " << mdEscape(d->name) << " is " << mdEscape(d->status) << " ("
                << mdEscape(d->clock_model);
            if (d->source_period_ns && d->dest_period_ns)
                out << ", " << periodText(*d->source_period_ns) << " ns / " << periodText(*d->dest_period_ns) << " ns";
            out << ").";
            out << "\n- Accept on " << mdEscape(d->source_clock) << " when " << mdEscape(d->accept)
                << " is high. Consume on " << mdEscape(d->dest_clock) << " when " << mdEscape(d->take) << " is high.\n";
            if (returning)
                out << "- After every take, sample " << mdEscape(d->return_ready) << " high on a later "
                    << mdEscape(d->source_clock) << " edge.\n";
            if (source)
                out << "- Sample offer " << mdEscape(d->source_offer) << " and ready " << mdEscape(d->return_ready)
                    << " before each source update.\n";
            for (const auto& assumption : d->assumptions)
                out << "- " << mdEscape(assumption) << "\n";
            const DeliveryOutcome* live = returning ? d.get() : d->liveness ? &*d->liveness : nullptr;
            if (live) {
                out << (returning ? "- Return to ready is " : "- Eventual take with both clocks running is ")
                    << live->status;
                if (!live->classification.empty())
                    out << " (" << live->classification << ")";
                out << ". " << mdEscape(live->reason) << "\n";
                if (live->loop_start)
                    out << (returning ? "- Repeat the return trace from step "
                                      : "- Repeat the separate liveness trace from step ")
                        << *live->loop_start + 1 << ".\n";
                if (const auto& exit = live->recovery) {
                    if (exit->trace.empty()) {
                        out << "- Recovery trace unavailable. " << mdEscape(exit->reason) << "\n";
                    } else {
                        out << "- From the start of the loop, recovery reaches "
                            << (returning ? "source readiness" : "a take") << " on edge " << exit->trace.size()
                            << (returning ? " (S)." : " (D).");
                        if (!exit->changed_inputs.empty()) {
                            out << " Replay the same edges and change only the final sample to";
                            for (const auto& [path, bit] : exit->changed_inputs)
                                out << " " << mdEscape(path) << "=" << int(bit);
                            out << ".";
                        } else {
                            out << " Replay the separate recovery trace in the JSON report.";
                        }
                        const auto& last = exit->trace.back();
                        if (!returning && last.expected != last.received)
                            out << " Expected " << last.expected << ", received " << last.received << ".";
                        out << "\n";
                    }
                }
            }
            if (!d->failure.empty() && !d->trace.empty()) {
                const auto& last = d->trace.back();
                out << "- Step " << d->trace.size() << " (" << last.edge << ") ended in " << mdEscape(d->failure);
                if (!last.expected.empty())
                    out << ", expected " << last.expected;
                if (source)
                    out << ", pending=" << int(last.pending) << ", ready=" << int(last.ready)
                        << ", offer=" << int(last.offer) << ", accept=" << int(last.accept);
                else if (d->progress_allow.empty())
                    out << (last.take ? ", received " : ", sent ") << (last.take ? last.received : last.sent);
                else
                    out << ", no take";
                out << ".\n";
            }
            for (const auto& [name, mode] : d->failure_modes) {
                if (name == d->failure)
                    continue;
                out << "- " << mdEscape(name);
                if (mode.status == "proven") {
                    out << " is unreachable.";
                } else if (mode.status == "unproven") {
                    out << " is unproven.";
                } else {
                    out << " occurs at step " << mode.trace.size() << " in its own trace.";
                    if (!mode.can_be_first)
                        out << " Whether it can occur first is unknown.";
                    else if (*mode.can_be_first)
                        out << " It can be the first acceptance error.";
                    else
                        out << " It requires an earlier acceptance error.";
                }
                if (!mode.reason.empty())
                    out << " " << mdEscape(mode.reason);
                out << "\n";
            }
        }
        if (c.hold_check) {
            if (c.hold_check->path_exclusion)
                out << "- CDC path: excluded";
            else if (const auto proof = holdProof(*c.hold_check);
                     !proof.kind.empty() && !c.hold_check->capture_interval)
                out << "- " << proof.label;
            else
                out << "- Data-hold: " << holdStatusToString(c.hold_check->status);
            out << ". " << mdEscape(c.hold_check->reason) << "\n";
            writeHoldLimits(out, *c.hold_check, "- ");
            writeHoldEvidence(out, *c.hold_check, "- ", "  ", mdEscape);
        }
        if (!c.recommendation.empty())
            out << "- Fix: " << mdEscape(c.recommendation) << "\n";
        if (!nested)
            out << "- Relationship: " << mdEscape(relationshipFor(c)) << "\n";
        if (!c.rationale.empty())
            out << "- Rationale: " << mdEscape(c.rationale) << mdEscape(phaseReason(c)) << "\n";
        if (c.timing_basis_ns.has_value())
            out << "- Timing Basis: " << c.timing_basis_ns.value() << " ns\n";
        if (c.sdc_false_path)
            out << "- SDC False Path: timing excluded; CDC classification unchanged\n";
        if (c.sdc_max_delay_constraint_ns)
            out << "- Declared SDC Max Delay: " << *c.sdc_max_delay_constraint_ns << " ns"
                << (c.sdc_max_delay_datapath_only ? " (datapath only)" : "") << "; not measured path delay\n";
        if (c.sdc_max_delay_ambiguous)
            out << "- SDC Max Delay: multiple matching constraints; resolve in STA\n";
        if (c.clock_phase) {
            const auto& p = *c.clock_phase;
            out << "- Declared clock phase " << mdEscape(p.id) << " (" << p.source_edge << " to " << p.dest_edge
                << "): " << p.offset_ps << " ps, " << mdEscape(p.reason);
            if (!p.owner.empty())
                out << ", owner " << mdEscape(p.owner);
            if (!p.date.empty())
                out << ", date " << mdEscape(p.date);
            out << "\n";
        }
        if (c.sdc_multicycle_setup_cycles || c.sdc_multicycle_hold_cycles) {
            out << "- Declared SDC Multicycle Path:";
            auto check = [&](const char* label, int cycles, std::optional<bool> start) {
                out << " " << label << " " << cycles << " cycles (" << (start ? "-" : "reference ")
                    << mcpReference(start) << ")";
            };
            if (c.sdc_multicycle_setup_cycles)
                check("setup", *c.sdc_multicycle_setup_cycles, c.sdc_multicycle_setup_start);
            if (c.sdc_multicycle_hold_cycles)
                check("hold", *c.sdc_multicycle_hold_cycles, c.sdc_multicycle_hold_start);
            out << ". Timing exception only, CDC classification unchanged.\n";
        }
        if (const auto review = timingReview(c, result_.clock_db); !review.empty()) {
            out << "- Verify in STA:";
            for (auto code : review)
                out << " " << code;
            out << "\n";
        }
        if (c.sdc_multicycle_ambiguous)
            out << "- SDC Multicycle Path: multiple matching constraints; resolve in STA\n";
        if (c.fifo_structure)
            out << "- Async FIFO Structure: " << mdEscape(c.fifo_structure->instance_path) << " ("
                << c.fifo_structure->role << ", gray evidence " << (c.fifo_structure->gray_proven ? "proven" : "named")
                << ")\n";
        out << "\n";
    };
    for (const auto& c : result_.crossings) {
        if (inputs.nested.contains(&c))
            continue;
        if (const auto it = inputs.branches.find(&c); it != inputs.branches.end()) {
            out << "### Input " << mdEscape(c.source_signal) << " (" << it->second.size()
                << " VIOLATION, 1 CAUTION)\n\n- Relationship: " << mdEscape(relationshipFor(c)) << "\n\n";
            for (const auto* branch : it->second)
                writeCrossing(*branch, true);
            writeCrossing(c, true);
        } else {
            writeCrossing(c, false);
        }
    }

    if (!result_.unused_waivers.empty()) {
        out << "## Unused Waivers\n\n";
        out << "These waiver entries matched no crossing in this run; delete them or update their patterns.\n\n";
        for (const auto& waiver : result_.unused_waivers) {
            out << "- " << mdEscape(waiver.id);
            if (!waiver.crossing.empty())
                out << " crossing `" << mdEscape(waiver.crossing) << "`";
            if (!waiver.pattern.empty())
                out << " pattern `" << mdEscape(waiver.pattern) << "`";
            out << "\n";
        }
        out << "\n";
    }
    if (!result_.unused_declarations.empty()) {
        out << "## Unused Declarations\n\n";
        out << "These declaration entries matched no eligible asynchronous VIOLATION/CAUTION crossing in this "
               "run; delete them or update their signal/crossing/pattern.\n\n";
        for (const auto& declaration : result_.unused_declarations) {
            out << "- " << mdEscape(declaration.id) << " (" << mdEscape(declaration.kind) << ")";
            if (!declaration.signal.empty())
                out << " signal `" << mdEscape(declaration.signal) << "`";
            if (!declaration.crossing.empty())
                out << " crossing `" << mdEscape(declaration.crossing) << "`";
            if (!declaration.pattern.empty())
                out << " pattern `" << mdEscape(declaration.pattern) << "`";
            out << "\n";
        }
        out << "\n";
    }
    if (!result_.unused_clock_phases.empty()) {
        out << "## Unused Clock Phases\n\n";
        for (const auto& p : result_.unused_clock_phases)
            out << "- " << mdEscape(p.id) << " from " << mdEscape(p.source_domain) << " " << p.source_edge << " to "
                << mdEscape(p.dest_domain) << " " << p.dest_edge << "\n";
    }
    return finishWrite(out);
}

std::filesystem::path ReportGenerator::generateHoldVcd(const std::filesystem::path& dir) const {
    const auto manifest = dir / "hold-index.md";
    std::ofstream list(manifest);
    if (!list.is_open())
        return manifest;
    list << "# Data-hold violations\n\n"
            "Open a waveform and locate late_change and hold_violation. "
            "Step N occurs at tick 10 × N. Timing is illustrative.\n\n";
    std::optional<ReportIndex> index;
    const auto location = [&](const std::string& signal) -> std::string {
        if (!index)
            index.emplace(result_, false);
        const auto match = index->find(signal);
        const auto* ff = match.first;
        const auto* manager = result_.sourceManager;
        if (!ff || !manager)
            return {};
        const auto where = [&](slang::SourceLocation loc) -> std::string {
            if (!loc.valid())
                return {};
            const std::string name(manager->getFileName(loc));
            return name.empty() ? "" : commoncli::reportPath(name) + ":" + std::to_string(manager->getLineNumber(loc));
        };
        auto text = where(ff->location);
        if (ff == match.last && ff->block) {
            const auto driver = where(ff->block->location);
            if (!driver.empty() && driver != text)
                text += " (driver " + driver + ")";
        }
        return text;
    };
    for (size_t i = 0; i < result_.crossings.size(); ++i) {
        const auto& row = result_.crossings[i];
        const auto& hold = row.hold_check;
        if (!hold || hold->status != HoldCheck::Status::Violated)
            continue;
        const auto source = location(row.source_signal), dest = location(row.dest_signal);
        const auto write = [&](const auto& check, const char* suffix) -> std::filesystem::path {
            const auto name = "hold-" + std::to_string(i + 1) + suffix + ".vcd";
            const auto path = dir / name;
            const auto& wave = check.waveform;
            if (!wave || check.trace.empty() || check.trace.size() != wave->steps.size())
                return path;
            std::ofstream out(path);
            if (!out.is_open())
                return path;
            wave->write(out, row, source, dest);
            out.close();
            if (!out)
                return path;
            wave->file = path.string();
            list << "## [" << name << "](" << name << ") · " << row.id << " · " << row.rule << "\n\n";
            if (const auto& p = hold->periodic; p && p->original_order_possible)
                list << (*suffix ? "Periodic data-hold at " + periodText(p->source_period_ns) + " ns / " +
                                       periodText(p->dest_period_ns) + " ns. "
                                 : "Free-clock data-hold. ");
            if (wave->change_step)
                list << "The source changed at step " << wave->change_step << ". ";
            list << "The receiver captured at step " << wave->steps.size() << ".\n\n"
                 << "    Source       " << row.source_signal << "  " << source << "\n"
                 << "    Destination  " << row.dest_signal << "  " << dest << "\n\n";
            if (const auto& d = hold->divider_replay; d && !*suffix) {
                list << "Parent clock " << d->parent_event << " " << d->parent_clock
                     << " may pause between steps. The VCD parent_edges count restarts at each step.\n\n"
                     << "    Reset  " << d->reset << " active " << d->reset_active << "\n";
                if (const auto& release = d->release)
                    list << "    " << release->reg << " releases after parent edge " << release->parent_edge << ".\n";
                for (const auto& tick : d->ticks)
                    list << "    Step " << tick.step << "  parent_edges=" << tick.parent_edges << "  "
                         << d->generated_event << " " << d->generated_clock << "\n";
                list << "\n";
            }
            return {};
        };
        if (auto error = write(*hold, ""); !error.empty())
            return error;
        if (const auto& p = hold->periodic; p && p->status == "violated")
            if (auto error = write(*p, "-periodic"); !error.empty())
                return error;
    }
    if (!index)
        list << "No data-hold violations in this run.\n";
    list.close();
    return list ? std::filesystem::path{} : manifest;
}

bool ReportGenerator::generateJSON(const std::filesystem::path& output_path) const {
    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    writeJSON(out);
    return finishWrite(out);
}

// These are physical edges before filtering and waivers. Include pairs
// within the same clock domain so the reset matrix is useful on its own.
static void writeStructuralSummary(std::ostream& out, const AnalysisResult& result) {
    using Pair = std::pair<std::string, std::string>;
    std::map<Pair, size_t> clocks, resets;
    std::map<std::tuple<std::string, std::string, bool>, size_t> pins;
    std::unordered_map<const ClockSource*, size_t> users;
    auto clock = [](const FFNode& ff) { return ff.domain ? ff.domain->canonical_name : std::string(); };
    auto reset = [](const FFNode& ff) { return ff.reset ? ff.reset->hier_path : std::string(); };
    for (const auto& node : result.ff_nodes) {
        if (!node)
            continue;
        if (node->domain)
            ++users[node->domain->source];
        if (node->reset)
            ++pins[{reset(*node), clock(*node), node->reset->is_async}];
    }
    for (const auto& e : result.edges) {
        if (!e.source || !e.dest)
            continue;
        ++clocks[{clock(*e.source), clock(*e.dest)}];
        ++resets[{reset(*e.source), reset(*e.dest)}];
    }
    auto quote = [](const std::string& text) { return "\"" + ReportGenerator::jsonEscape(text) + "\""; };
    out << "  \"structural\": {\n    \"flops\": " << result.ff_nodes.size() << ",\n    \"clocks\": [";
    bool comma = false;
    for (const auto& c : result.clock_db.sources) {
        if (c->type == ClockSource::Type::AutoDetected && !users.contains(c.get()))
            continue;
        const auto origin = c->declaration == ClockSource::Declaration::Sgdc   ? "sgdc"
                            : c->declaration == ClockSource::Declaration::Sdc  ? "sdc"
                            : c->declaration == ClockSource::Declaration::Yaml ? "yaml"
                            : c->type == ClockSource::Type::AutoDetected       ? "inferred"
                                                                               : "derived";
        out << (comma ? "," : "") << "\n      {\"source\": " << quote(c->name) << ", \"origin\": " << quote(origin)
            << ", \"signal\": " << quote(c->origin_signal)
            << ", \"master\": " << quote(c->master ? c->master->name : "") << ", \"flops\": " << users[c.get()]
            << ", \"period_ns\": ";
        if (c->period_ns)
            out << periodText(*c->period_ns);
        else
            out << "null";
        if (c->sgdc_edges)
            out << ", \"edges_ns\": [" << periodText(c->sgdc_edges->first) << ", " << periodText(c->sgdc_edges->second)
                << "]";
        if (!c->sgdc_domain.empty())
            out << ", \"domain\": " << quote(c->sgdc_domain);
        out << "}";
        comma = true;
    }
    auto matrix = [&](const char* key, const auto& pairs) {
        out << "\n    ],\n    " << quote(key) << ": [";
        bool first = true;
        for (const auto& [pair, count] : pairs) {
            out << (first ? "" : ",") << "\n      {\"from\": " << quote(pair.first)
                << ", \"to\": " << quote(pair.second) << ", \"edges\": " << count << "}";
            first = false;
        }
    };
    matrix("clock_matrix", clocks);
    matrix("reset_matrix", resets);
    matrix("rdc_matrix", result.structural->rdc_edges);
    out << "\n    ],\n    \"reset_clocks\": [";
    comma = false;
    for (const auto& [key, count] : pins) {
        const auto& [pin, domain, async] = key;
        out << (comma ? "," : "") << "\n      {\"reset\": " << quote(pin) << ", \"clock\": " << quote(domain)
            << ", \"async\": " << (async ? "true" : "false") << ", \"flops\": " << count << "}";
        comma = true;
    }
    out << "\n    ],\n    \"ports\": [";
    comma = false;
    for (const auto& port : result.structural->ports) {
        out << (comma ? "," : "") << "\n      {\"port\": " << quote(port.port)
            << ", \"direction\": " << quote(port.input ? "input" : "output") << ", \"domains\": [";
        for (size_t i = 0; i < port.domains.size(); ++i)
            out << (i ? ", " : "") << quote(port.domains[i]);
        if (!port.driver_aliases.empty()) {
            out << "], \"driver_aliases\": [";
            for (size_t i = 0; i < port.driver_aliases.size(); ++i)
                out << (i ? ", " : "") << quote(port.driver_aliases[i]);
        }
        out << "]}";
        comma = true;
    }
    out << "\n    ]\n  },\n";
}

static void writeTraceIssues(std::ostream& out, uint8_t issues) {
    if (!issues)
        return;
    out << ",\"trace_issues\":[";
    bool comma = false;
    auto issue = [&](uint8_t bit, const char* kind, size_t limit = 0) {
        if (!(issues & bit))
            return;
        if (comma)
            out << ',';
        out << "{\"kind\":\"" << kind << "\"";
        if (limit)
            out << ",\"limit\":" << limit;
        out << '}';
        comma = true;
    };
    issue(TraceGap::feedback, "feedback");
    issue(TraceGap::origins, "origin_limit", TraceGap::maxOrigins);
    issue(TraceGap::traversal, "traversal_limit", TraceGap::maxExpansions);
    for (auto limit : TraceGap::storageLimits)
        issue(limit.bit, limit.kind, limit.limit);
    out << ']';
}

void ReportGenerator::writeJSON(std::ostream& out, RtlContext* rtl) const {
    std::unordered_set<const ClockSource*> knownRoots;
    for (const auto& [path, root] : result_.clock_db.root_by_path)
        knownRoots.insert(root);
    auto rootName = [&](const ClockDomain* domain) -> std::string {
        if (!domain || !domain->source)
            return {};
        auto* source = domain->source;
        const ClockSource* root = nullptr;
        auto it = result_.clock_db.root_by_path.find(source->origin_signal);
        if (it != result_.clock_db.root_by_path.end())
            root = it->second;
        for (const auto* net : domain->nets) {
            auto netRoot = result_.clock_db.root_by_path.find(net->hier_path);
            if (netRoot == result_.clock_db.root_by_path.end())
                continue;
            if (root && root != netRoot->second)
                return {};
            root = netRoot->second;
        }
        if (root)
            return root->name;
        if (knownRoots.contains(source))
            return source->name;
        return {};
    };
    // A domain may have thousands of aliases shared by many crossings.
    // Cache ambiguous roots too, and keep opposite sampling edges distinct.
    std::unordered_map<const ClockDomain*, std::string> roots;
    auto escapedRoot = [&](const ClockDomain* domain) -> const std::string& {
        auto [it, inserted] = roots.try_emplace(domain);
        if (inserted)
            it->second = jsonEscape(rootName(domain));
        return it->second;
    };
    out << "{\n";
    out << "  \"version\": \"" << kCdcReportVersion << "\",\n";
    out << "  \"tool_version\": \"" << SVLENS_VERSION << "\",\n";
    out << "  \"summary\": {\n";
    out << "    \"violations\": " << result_.violation_count() << ",\n";
    out << "    \"cautions\": " << result_.caution_count() << ",\n";
    out << "    \"conventions\": " << result_.convention_count() << ",\n";
    out << "    \"info\": " << result_.info_count() << ",\n";
    out << "    \"waived\": " << result_.waived_count() << "\n";
    out << "  },\n";

    if (const HoldSummary holds(result_); holds.checked || holds.direct) {
        out << "  \"data_hold_summary\": {\"checked\": " << holds.checked;
        for (const auto& [status, count] : holds.statuses)
            out << ", \"" << status << "\": " << count;
        out << ", \"direct_without_check\": " << holds.direct << ", \"proof_kinds\": {";
        bool comma = false;
        for (const auto& [kind, group] : holds.proofs) {
            out << (comma ? ", " : "") << "\"" << kind << "\": " << group.count;
            comma = true;
        }
        out << "}},\n";
    }

    if (!result_.clock_db.clock_case_analysis.empty()) {
        out << "  \"clock_case_analysis\": {";
        bool comma = false;
        for (const auto& [name, high] : result_.clock_db.clock_case_analysis) {
            out << (comma ? ", " : "") << "\"" << jsonEscape(name) << "\": " << int(high);
            comma = true;
        }
        out << "},\n";
    }

    if (const auto& db = result_.clock_db; !db.sgdc_port_clocks.empty()) {
        std::map<std::string, std::string> clocks;
        for (const auto& [port, domain] : db.sgdc_port_clocks)
            clocks.emplace(port, domain->source->origin_signal);
        out << "  \"sgdc_port_clocks\": {";
        bool comma = false;
        for (const auto& [port, clock] : clocks) {
            out << (comma ? ", " : "") << "\"" << jsonEscape(port) << "\": \"" << jsonEscape(clock) << "\"";
            comma = true;
        }
        out << "},\n";
    }

    if (const auto& db = result_.clock_db; !db.sgdc_resets.empty()) {
        out << "  \"sgdc_reset_declarations\": {";
        bool comma = false;
        for (const auto& [path, high] : std::map<std::string, bool>(db.sgdc_resets.begin(), db.sgdc_resets.end())) {
            out << (comma ? ", " : "") << "\"" << jsonEscape(path) << "\": {\"active\": " << int(high)
                << ", \"synchronous\": " << (db.sgdc_reset_sync.at(path) ? "true" : "false") << "}";
            comma = true;
        }
        out << "},\n";
    }

    const auto sourceGroups = collectSourceGroups(result_);
    out << "  \"source_groups\": [";
    for (size_t i = 0; i < sourceGroups.size(); ++i) {
        const auto& g = sourceGroups[i];
        out << (i ? "," : "") << "\n    {\"source\": \"" << jsonEscape(g.source)
            << "\", \"violations\": " << g.violations << ", \"cautions\": " << g.cautions
            << ", \"conventions\": " << g.conventions << ", \"info\": " << g.info << ", \"waived\": " << g.waived
            << ", \"total\": " << g.total() << "}";
    }
    out << (sourceGroups.empty() ? "],\n" : "\n  ],\n");

    const auto pairs = dividedPairs(result_);
    out << "  \"divided_clock_pairs\": [";
    for (size_t i = 0; i < pairs.size(); ++i) {
        const auto& [row, count] = pairs[i];
        out << (i ? "," : "") << "\n    {\"source_domain\": \"" << jsonEscape(row->source_domain->canonical_name)
            << "\", \"dest_domain\": \"" << jsonEscape(row->dest_domain->canonical_name) << "\", \"source_edge\": \""
            << edgeName(row->source_domain->edge) << "\", \"dest_edge\": \"" << edgeName(row->dest_domain->edge)
            << "\", \"cautions\": " << count << ", \"phase_id\": ";
        if (row->clock_phase)
            out << "\"" << jsonEscape(row->clock_phase->id) << "\"";
        else
            out << "null";
        out << "}";
    }
    out << (pairs.empty() ? "],\n" : "\n  ],\n");

    if (result_.structural)
        writeStructuralSummary(out, result_);
    out << "  \"domains\": [\n";
    for (size_t i = 0; i < result_.clock_db.domains.size(); i++) {
        auto& d = result_.clock_db.domains[i];
        out << "    {\"name\": \"" << jsonEscape(d->canonical_name) << "\", \"source\": \""
            << jsonEscape(d->source->name) << "\", \"root_source\": \"" << escapedRoot(d.get())
            << "\", \"period_ns\": ";
        if (d->source->period_ns && std::isfinite(*d->source->period_ns) && *d->source->period_ns > 0)
            out << periodText(*d->source->period_ns);
        else
            out << "null";
        out << "}";
        if (i + 1 < result_.clock_db.domains.size()) out << ",";
        out << "\n";
    }
    out << "  ],\n";

    // Reset usage is a sink-side inventory, not a proven RDC tree.
    const auto resetUsage = collectResetUsage(result_);
    out << "  \"reset_usage\": [\n";
    size_t resetIndex = 0;
    for (const auto& [signal, usage] : resetUsage) {
        const char* polarity = usage.mixed_polarity                                 ? "mixed"
                               : usage.polarity == ResetSignal::Polarity::ActiveLow ? "active_low"
                                                                                    : "active_high";
        out << "    {\"signal\": \"" << jsonEscape(signal)
            << "\", \"asynchronous\": " << (usage.asynchronous ? "true" : "false") << ", \"polarity\": \"" << polarity
            << "\", \"ff_count\": " << usage.ff_count;
        if (!usage.driver_unresolved_or_mixed && !usage.driver_ff.empty()) {
            out << ", \"driver_ff\": \"" << jsonEscape(usage.driver_ff) << "\", \"source_domain\": \""
                << jsonEscape(usage.source_domain) << "\"";
            if (usage.driver_polarity_known_for_all && usage.driver_inverted)
                out << ", \"driver_inverted\": " << (*usage.driver_inverted ? "true" : "false");
        }
        out << ", \"dest_domains\": [";
        size_t domainIndex = 0;
        for (const auto& domain : usage.dest_domains) {
            if (domainIndex++)
                out << ", ";
            out << "\"" << jsonEscape(domain) << "\"";
        }
        out << "]";
        if (!usage.conditional_mux_outputs.empty()) {
            out << ", \"conditional_muxes\": [";
            size_t muxIndex = 0;
            for (const auto& output : usage.conditional_mux_outputs) {
                const auto& mux = result_.clock_db.reset_mux_inputs.at(output);
                if (muxIndex++)
                    out << ", ";
                out << "{\"output\": \"" << jsonEscape(output) << "\", \"input0\": \"" << jsonEscape(mux.input0)
                    << "\", \"input1\": \"" << jsonEscape(mux.input1) << "\", \"select\": \"" << jsonEscape(mux.select)
                    << "\"";
                if (mux.selected_input)
                    out << ", \"selected_input\": " << (*mux.selected_input ? 1 : 0);
                if (!mux.input0_source.empty())
                    out << ", \"input0_source\": \"" << jsonEscape(mux.input0_source) << "\"";
                if (!mux.input1_source.empty())
                    out << ", \"input1_source\": \"" << jsonEscape(mux.input1_source) << "\"";
                if (!mux.select_source.empty())
                    out << ", \"select_source\": \"" << jsonEscape(mux.select_source) << "\"";
                auto writeDependencies = [&](const char* name, const std::vector<std::string>& dependencies) {
                    if (dependencies.empty())
                        return;
                    out << ", \"" << name << "\": [";
                    for (size_t i = 0; i < dependencies.size(); ++i) {
                        if (i)
                            out << ", ";
                        out << "\"" << jsonEscape(dependencies[i]) << "\"";
                    }
                    out << "]";
                };
                writeDependencies("input0_dependencies", mux.input0_dependencies);
                writeDependencies("input1_dependencies", mux.input1_dependencies);
                writeDependencies("select_dependencies", mux.select_dependencies);
                auto writeCandidateFFs = [&](const char* name, const ResetUsageRecord::BranchFFs& branch) {
                    if (branch.candidates.empty())
                        return;
                    out << ", \"" << name << "\": [";
                    size_t candidateIndex = 0;
                    for (const auto& [candidate, inverted] : branch.candidates) {
                        const auto& [path, domain] = candidate;
                        if (candidateIndex++)
                            out << ", ";
                        out << "{\"path\": \"" << jsonEscape(path) << "\"";
                        if (!domain.empty())
                            out << ", \"domain\": \"" << jsonEscape(domain) << "\"";
                        if (inverted)
                            out << ", \"inverted\": " << (*inverted ? "true" : "false");
                        else
                            out << ", \"inversion_ambiguous\": true";
                        out << "}";
                    }
                    out << "]";
                };
                if (auto candidates = usage.mux_branch_ffs.find(output); candidates != usage.mux_branch_ffs.end()) {
                    writeCandidateFFs("input0_candidate_ffs", candidates->second[0]);
                    writeCandidateFFs("input1_candidate_ffs", candidates->second[1]);
                }
                out << "}";
            }
            out << "]";
        }
        if (usage.mux_trace_truncated)
            out << ", \"conditional_mux_trace_truncated\": true";
        out << "}";
        if (++resetIndex < resetUsage.size())
            out << ",";
        out << "\n";
    }
    out << "  ],\n";

    const auto svaIds = includeSvaIds_ ? svaUniqueIds(result_.crossings) : std::vector<std::string>{};
    const ReceiverOutputs receiverOutputs(result_);
    const ReportIndex index(result_, includeSvaIds_);
    std::unordered_map<std::string, std::string> escapedPaths;
    const auto escapedFile = [&](slang::SourceLocation location) -> std::string_view {
        if (!location.valid())
            return {};
        const std::string filename(result_.sourceManager->getFileName(location));
        if (filename.empty())
            return {};
        auto [file, inserted] = escapedPaths.try_emplace(filename);
        if (inserted)
            file->second = jsonEscape(commoncli::reportPath(filename));
        return file->second;
    };
    auto writeSourceLocation = [&](const char* prefix, const std::string& signal, bool includeWrites,
                                   slang::SourceLocation call = {}) {
        if (!result_.sourceManager)
            return;
        const auto location = call.valid() ? call : index.location(signal);
        if (auto file = escapedFile(location); !file.empty()) {
            if (rtl)
                rtl->add(location);
            out << ", \"" << prefix << "_file\": \"" << file << "\"";
            out << ", \"" << prefix << "_line\": " << result_.sourceManager->getLineNumber(location);
            out << ", \"" << prefix << "_column\": " << result_.sourceManager->getColumnNumber(location);
        }
        if (!includeWrites)
            return;
        bool started = false;
        for (const auto loc : index.writeSites(signal)) {
            const auto file = escapedFile(loc);
            if (file.empty())
                continue;
            if (rtl)
                rtl->add(loc);
            if (!started)
                out << ", \"" << prefix << "_writes\": [";
            else
                out << ", ";
            started = true;
            out << "{\"file\": \"" << file << "\", \"line\": " << result_.sourceManager->getLineNumber(loc)
                << ", \"column\": " << result_.sourceManager->getColumnNumber(loc) << "}";
        }
        if (started)
            out << "]";
    };
    out << "  \"crossings\": [\n";
    for (size_t i = 0; i < result_.crossings.size(); i++) {
        auto& c = result_.crossings[i];
        out << "    {\"id\": \"" << jsonEscape(c.id) << "\", \"source\": \"" << jsonEscape(c.source_signal)
            << "\", \"dest\": \"" << jsonEscape(c.dest_signal) << "\", \"source_domain\": \""
            << jsonEscape(c.source_domain ? c.source_domain->canonical_name : "") << "\", \"dest_domain\": \""
            << jsonEscape(c.dest_domain ? c.dest_domain->canonical_name : "") << "\", \"source_root_domain\": \""
            << escapedRoot(c.source_domain) << "\", \"dest_root_domain\": \"" << escapedRoot(c.dest_domain) << "\"";

        out << ", \"capture_conditions\": [";
        for (size_t j = 0; j < c.capture_conditions.size(); ++j) {
            if (j)
                out << ", ";
            out << "\"" << jsonEscape(c.capture_conditions[j]) << "\"";
        }
        out << "]";

        // Path field
        out << ", \"path\": [";
        for (size_t j = 0; j < c.path.size(); j++) {
            out << "\"" << jsonEscape(c.path[j]) << "\"";
            if (j + 1 < c.path.size()) out << ", ";
        }
        const auto outputs = receiverOutputs.forGroup(c);
        for (const auto* port : outputs)
            out << ", \"" << jsonEscape(*port) << "\"";
        out << "]";
        if (!outputs.empty())
            out << ", \"receiver_count\": " << c.path.size();

        // Category, severity, sync_type
        out << ", \"category\": \"" << categoryToString(c.category) << "\"";
        out << ", \"severity\": \"" << severityToString(c.severity) << "\"";
        out << ", \"sync_type\": \"" << syncTypeToString(c.sync_type) << "\"";
        if (c.sync_stages)
            out << ", \"sync_stages\": " << *c.sync_stages;
        if (const auto& sel = c.capture_selector; sel && c.sync_type == SyncType::None) {
            out << ", \"capture_selector\": {\"signal\": \"" << jsonEscape(sel->signal) << "\", \"clock\": \""
                << jsonEscape(sel->clock) << "\", \"edge\": \"" << edgeName(sel->edge) << "\", \"receiver_clock\": \""
                << jsonEscape(sel->receiver_clock) << "\", \"receiver_edge\": \"" << edgeName(sel->receiver_edge)
                << "\", \"reason\": \"" << jsonEscape(sel->reason) << "\"";
            const auto sites = index.writeSites(sel->signal);
            if (sites.size() == 1)
                writeSourceLocation("driver", sel->signal, false, sites.front());
            out << '}';
        }
        if (const auto& read = c.blocking_read) {
            out << ", \"blocking_read\": {\"signal\": \"" << jsonEscape(read->signal) << "\"";
            if (read->write.valid())
                writeSourceLocation("write", read->signal, false, read->write);
            if (read->read.valid())
                writeSourceLocation("read", read->signal, false, read->read);
            out << '}';
        }
        if (const auto& read = c.stage_read) {
            out << ", \"stage_read\": {\"reader\": \"" << jsonEscape(read->reader)
                << "\", \"first_offset\": " << read->first_offset << ", \"reader_offset\": " << read->reader_offset
                << ", \"kind\": \"" << (read->other_first_offset ? "shared" : "copy") << "\"";
            if (read->other_first_offset)
                out << ", \"other_first_offset\": " << *read->other_first_offset;
            if (read->other_reader_offset)
                out << ", \"other_reader_offset\": " << *read->other_reader_offset;
            out << '}';
        }
        if (!c.lane_evidence.empty()) {
            out << ", \"lane_evidence\": [";
            for (const auto& lane : c.lane_evidence) {
                if (&lane != &c.lane_evidence.front())
                    out << ", ";
                out << "{\"source_lo\": " << lane.source_lo << ", \"dest_lo\": " << lane.dest_lo
                    << ", \"width\": " << lane.width << ", \"kind\": \"" << lane.kind << "\"";
                if (lane.copies)
                    out << ", \"copies\": " << *lane.copies;
                if (!lane.witness.empty())
                    out << ", \"witness\": \"" << jsonEscape(lane.witness) << "\"";
                out << "}";
            }
            out << "]";
        }
        const bool includeWrites = c.category == ViolationCategory::Violation ||
                                   c.category == ViolationCategory::Caution || c.declaration.has_value();
        writeSourceLocation("source", c.source_signal, includeWrites,
                            c.task_limit ? c.task_limit->call : slang::SourceLocation{});
        writeSourceLocation("dest", c.dest_signal, includeWrites,
                            c.task_limit ? c.task_limit->stopped_at : slang::SourceLocation{});

        if (const auto& stop = c.task_limit) {
            out << ", \"task_limit\": {\"kind\": \"" << jsonEscape(stop->kind) << "\"";
            if (!stop->signal.empty())
                out << ", \"signal\": \"" << jsonEscape(stop->signal) << "\"";
            else if (stop->limit)
                out << ", \"limit\": " << stop->limit;
            out << "}";
            if (const auto& context = stop->context; context && !context->target_kind.empty()) {
                out << ", \"task_context\": {\"target_kind\": \"" << jsonEscape(context->target_kind)
                    << "\", \"cause\": \"" << jsonEscape(context->cause) << "\"";
                if (const auto* sm = result_.sourceManager) {
                    const auto loc = context->location;
                    if (auto file = escapedFile(loc); !file.empty()) {
                        if (rtl)
                            rtl->add(loc);
                        out << ", \"file\": \"" << file << "\", \"line\": " << sm->getLineNumber(loc)
                            << ", \"column\": " << sm->getColumnNumber(loc);
                    }
                }
                out << "}";
            }
        }
        writeTraceIssues(out, c.trace_issues);
        // Rule
        out << ", \"rule\": \"" << jsonEscape(c.rule) << "\"";
        if (includeSvaIds_) {
            std::vector<std::string> assertionIds;
            if (auto assertion = svaSyncAssertion(index, c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (auto assertion = svaFifoGrayAssertion(index, c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (auto assertion = svaFifoTransferAssertion(index, c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (auto assertion = svaReqAckAssertion(index, c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (auto assertion = svaReqAckDataAssertion(c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (!assertionIds.empty())
                out << ", \"sva_assertion_id\": \"" << assertionIds.front() << "\"";
            if (assertionIds.size() > 1) {
                out << ", \"sva_assertion_ids\": [";
                for (size_t assertionIndex = 0; assertionIndex < assertionIds.size(); ++assertionIndex) {
                    if (assertionIndex)
                        out << ", ";
                    out << "\"" << assertionIds[assertionIndex] << "\"";
                }
                out << "]";
            }
        }

        // Recommendation
        out << ", \"recommendation\": \"" << jsonEscape(c.recommendation) << "\"";
        out << ", \"relationship\": \"" << jsonEscape(relationshipFor(c)) << "\"";
        out << ", \"rationale\": \"" << jsonEscape(c.rationale) << jsonEscape(phaseReason(c)) << "\"";
        if (const auto* phase = dynamicPhase(c)) {
            out << ", \"dynamic_phase\": {\"root\": \"" << jsonEscape(phase->root)
                << "\", \"source_select\": " << (phase->source_select ? "true" : "false")
                << ", \"dest_select\": " << (phase->dest_select ? "true" : "false") << ", \"steady_edges\": \""
                << (!phase->opposite_edges   ? "unresolved"
                    : *phase->opposite_edges ? "opposite_edge"
                                             : "same_edge")
                << "\"";
            auto writeControls = [&](const char* key, const PhaseControls& controls) {
                if (!controls)
                    return;
                out << ", \"" << key << "\": [";
                for (const auto& control : *controls) {
                    if (&control != &controls->front())
                        out << ", ";
                    out << "{\"signal\": \"" << jsonEscape(control.signal) << "\", \"kind\": \""
                        << (control.is_register ? "register" : "input") << "\"";
                    if (!control.clock_root.empty())
                        out << ", \"clock_root\": \"" << jsonEscape(control.clock_root) << "\"";
                    out << "}";
                }
                out << "]";
            };
            writeControls("source_controls", phase->source_controls);
            writeControls("dest_controls", phase->dest_controls);
            out << "}";
        }
        if (c.waiver) {
            const auto& w = *c.waiver;
            out << ", \"waiver\": {\"id\": \"" << jsonEscape(w.id) << "\", \"source\": \""
                << (w.inline_comment ? "inline_comment" : "waiver_file") << "\"";
            if (!w.crossing.empty())
                out << ", \"crossing\": \"" << jsonEscape(w.crossing) << "\"";
            if (!w.pattern.empty())
                out << ", \"pattern\": \"" << jsonEscape(w.pattern) << "\"";
            out << ", \"reason\": \"" << jsonEscape(w.reason) << "\", \"owner\": \"" << jsonEscape(w.owner)
                << "\", \"date\": \"" << jsonEscape(w.date) << "\", \"original_id\": \"" << jsonEscape(w.original_id)
                << "\", \"original_category\": \"" << categoryToString(w.original_category) << "\"}";
        }
        if (c.declaration) {
            const auto& d = *c.declaration;
            out << ", \"declaration\": {\"id\": \"" << jsonEscape(d.id) << "\", \"kind\": \"" << jsonEscape(d.kind)
                << "\"";
            if (!d.signal.empty())
                out << ", \"signal\": \"" << jsonEscape(d.signal) << "\"";
            if (!d.crossing.empty())
                out << ", \"crossing\": \"" << jsonEscape(d.crossing) << "\"";
            if (!d.pattern.empty())
                out << ", \"pattern\": \"" << jsonEscape(d.pattern) << "\"";
            out << ", \"reason\": \"" << jsonEscape(d.reason) << "\", \"owner\": \"" << jsonEscape(d.owner)
                << "\", \"date\": \"" << jsonEscape(d.date) << "\", \"original_id\": \"" << jsonEscape(d.original_id)
                << "\", \"original_category\": \"" << categoryToString(d.original_category) << "\"}";
        }
        if (c.timing_basis_ns.has_value())
            out << ", \"timing_basis_ns\": " << c.timing_basis_ns.value();
        else
            out << ", \"timing_basis_ns\": null";
        out << ", \"sdc_false_path\": " << (c.sdc_false_path ? "true" : "false");
        if (c.sdc_max_delay_constraint_ns)
            out << ", \"sdc_max_delay_constraint_ns\": " << *c.sdc_max_delay_constraint_ns;
        else
            out << ", \"sdc_max_delay_constraint_ns\": null";
        out << ", \"sdc_max_delay_datapath_only\": " << (c.sdc_max_delay_datapath_only ? "true" : "false");
        out << ", \"sdc_max_delay_ambiguous\": " << (c.sdc_max_delay_ambiguous ? "true" : "false");
        if (c.sdc_multicycle_setup_cycles)
            out << ", \"sdc_multicycle_setup_cycles\": " << *c.sdc_multicycle_setup_cycles;
        else
            out << ", \"sdc_multicycle_setup_cycles\": null";
        if (c.sdc_multicycle_hold_cycles)
            out << ", \"sdc_multicycle_hold_cycles\": " << *c.sdc_multicycle_hold_cycles;
        else
            out << ", \"sdc_multicycle_hold_cycles\": null";
        out << ", \"sdc_multicycle_start_referenced\": " << (c.sdc_multicycle_start_referenced ? "true" : "false");
        out << ", \"sdc_multicycle_ambiguous\": " << (c.sdc_multicycle_ambiguous ? "true" : "false");
        if (c.sdc_multicycle_setup_cycles)
            out << ", \"sdc_multicycle_setup_reference\": \"" << mcpReference(c.sdc_multicycle_setup_start) << "\"";
        if (c.sdc_multicycle_hold_cycles)
            out << ", \"sdc_multicycle_hold_reference\": \"" << mcpReference(c.sdc_multicycle_hold_start) << "\"";
        if (const auto review = timingReview(c, result_.clock_db); !review.empty()) {
            if (c.source_domain && c.dest_domain)
                out << ", \"source_edge\": \"" << edgeName(c.source_domain->edge) << "\", \"dest_edge\": \""
                    << edgeName(c.dest_domain->edge) << "\"";
            out << ", \"timing_review\": [";
            for (size_t j = 0; j < review.size(); ++j)
                out << (j ? ", " : "") << "\"" << review[j] << "\"";
            out << "]";
        }
        if (c.clock_phase) {
            out << ", \"clock_phase\": ";
            writePhase(out, *c.clock_phase);
        }
        const auto list = [&](const char* key, const std::vector<std::string>& items, bool first = false) {
            out << (first ? "" : ", ") << "\"" << key << "\": [";
            for (size_t j = 0; j < items.size(); ++j)
                out << (j ? ", " : "") << "\"" << jsonEscape(items[j]) << "\"";
            out << "]";
        };
        if (!c.fifo_review.empty())
            list("fifo_review", c.fifo_review);
        if (c.direct_capture)
            out << ", \"direct_capture\": true";
        if (const auto& d = c.delivery_check) {
            const auto quote = [](const std::string& value) { return "\"" + jsonEscape(value) + "\""; };
            out << ", " << quote(c.relationship + "_check") << ": "
                << "{\"name\": " << quote(d->name) << ", \"clock_model\": " << quote(d->clock_model)
                << ", \"source_clock\": " << quote(d->source_clock) << ", \"dest_clock\": " << quote(d->dest_clock);
            if (d->source_period_ns)
                out << ", \"source_period_ns\": " << periodText(*d->source_period_ns);
            if (d->dest_period_ns)
                out << ", \"dest_period_ns\": " << periodText(*d->dest_period_ns);
            if (!d->return_ready.empty())
                out << ", \"return_ready\": " << quote(d->return_ready);
            if (!d->source_offer.empty())
                out << ", \"source_offer\": " << quote(d->source_offer);
            if (!d->progress_allow.empty())
                out << ", \"progress_allow\": " << quote(d->progress_allow)
                    << ", \"progress_source_edges\": " << d->progress_source_edges
                    << ", \"progress_dest_edges\": " << d->progress_dest_edges;
            out << ", \"accept\": " << quote(d->accept) << ", \"take\": " << quote(d->take)
                << ", \"reset\": " << quote(d->reset) << ", \"reset_active\": " << int(d->reset_active)
                << ", \"sent\": " << quote(c.source_signal) << ", \"received\": " << quote(c.dest_signal)
                << ", \"status\": " << quote(d->status);
            if (!d->failure.empty())
                out << ", \"failure\": " << quote(d->failure);
            out << ", \"reason\": " << quote(d->reason);
            list("assumptions", d->assumptions);
            const auto writeInputs = [&](const auto& inputs) {
                out << "{";
                bool comma = false;
                for (const auto& [path, high] : inputs) {
                    out << (comma ? ", " : "") << quote(path) << ": " << int(high);
                    comma = true;
                }
                out << "}";
            };
            const auto writeTrace = [&](const std::vector<DeliveryCheck::Step>& steps) {
                out << "\"trace\": [";
                for (size_t j = 0; j < steps.size(); ++j) {
                    const auto& step = steps[j];
                    out << (j ? ", " : "") << "{\"edge\": \"" << step.edge << "\", \"inputs\": ";
                    writeInputs(step.inputs);
                    if (!d->return_ready.empty())
                        out << ", \"ready\": " << (step.ready ? "true" : "false");
                    if (!d->source_offer.empty())
                        out << ", \"offer\": " << (step.offer ? "true" : "false")
                            << ", \"pending\": " << (step.pending ? "true" : "false");
                    out << ", \"accept\": " << (step.accept ? "true" : "false")
                        << ", \"take\": " << (step.take ? "true" : "false") << ", \"sent\": " << quote(step.sent)
                        << ", \"expected\": " << quote(step.expected) << ", \"received\": " << quote(step.received)
                        << "}";
                }
                out << "]";
            };
            const auto writeOutcome = [&](const DeliveryOutcome& result) {
                if (!result.classification.empty())
                    out << ", \"classification\": " << quote(result.classification);
                if (result.loop_start)
                    out << ", \"loop_start\": " << *result.loop_start;
                out << ", ";
                writeTrace(result.trace);
                if (const auto& exit = result.recovery) {
                    out << ", \"recovery\": {";
                    if (!exit->reason.empty())
                        out << "\"reason\": " << quote(exit->reason) << ", ";
                    if (!exit->changed_inputs.empty()) {
                        out << "\"changed_inputs\": ";
                        writeInputs(exit->changed_inputs);
                        out << ", ";
                    }
                    writeTrace(exit->trace);
                    out << "}";
                }
            };
            writeOutcome(*d);
            if (!d->failure_modes.empty()) {
                out << ", \"failure_modes\": {";
                bool comma = false;
                for (const auto& [name, mode] : d->failure_modes) {
                    out << (comma ? ", " : "") << quote(name) << ": {\"status\": " << quote(mode.status);
                    comma = true;
                    if (mode.can_be_first)
                        out << ", \"can_be_first\": " << (*mode.can_be_first ? "true" : "false");
                    if (name == d->failure) {
                        out << ", \"primary_trace\": true";
                    } else if (!mode.trace.empty()) {
                        out << ", ";
                        writeTrace(mode.trace);
                    }
                    if (!mode.reason.empty())
                        out << ", \"reason\": " << quote(mode.reason);
                    out << "}";
                }
                out << "}";
            }
            if (const auto& live = d->liveness) {
                out << ", \"liveness\": {\"status\": " << quote(live->status)
                    << ", \"reason\": " << quote(live->reason);
                writeOutcome(*live);
                out << "}";
            }
            out << "}";
        }
        if (c.hold_check) {
            const auto& hold = *c.hold_check;
            out << ", \"hold_check\": {\"status\": \"" << holdStatusToString(hold.status) << "\", \"reason\": \""
                << jsonEscape(hold.reason) << "\"";
            if (const auto proof = holdProof(hold); !proof.kind.empty())
                out << ", \"proof_kind\": \"" << proof.kind << "\", \"proof_label\": \""
                    << jsonEscape(std::string(proof.label)) << "\"";
            if (const auto& d = hold.divider_replay) {
                out << ", \"divider_replay\": {\"side\": \"" << d->side << "\", \"generated_clock\": \""
                    << jsonEscape(d->generated_clock) << "\", \"generated_event\": \"" << d->generated_event
                    << "\", \"parent_clock\": \"" << jsonEscape(d->parent_clock) << "\", \"parent_event\": \""
                    << d->parent_event << "\", \"reset\": \"" << jsonEscape(d->reset)
                    << "\", \"reset_active\": " << d->reset_active << ", \"state_bits\": " << d->state_bits
                    << ", \"folded_gates\": " << d->folded_gates;
                if (const auto& release = d->release)
                    out << ", \"release\": {\"register\": \"" << jsonEscape(release->reg)
                        << "\", \"active\": " << release->active << ", \"parent_edge\": " << release->parent_edge
                        << "}";
                out << ", \"ticks\": [";
                for (size_t i = 0; i < d->ticks.size(); ++i)
                    out << (i ? ", " : "") << "{\"step\": " << d->ticks[i].step
                        << ", \"parent_edges\": " << d->ticks[i].parent_edges << "}";
                out << "]}";
            }
            const auto limits = [&](const auto& result) {
                if (const auto& stop = result.clock_replay) {
                    const auto describe = [&](std::string_view prefix,
                                              const HoldCheck::ClockReplay::SamplingClock& clock) {
                        out << ", \"" << prefix << "register\": \"" << jsonEscape(clock.reg) << "\", \"" << prefix
                            << "clock\": \"" << jsonEscape(clock.pin) << "\", \"" << prefix << "event\": \""
                            << clock.event << "\", \"" << prefix << "edge\": \"" << jsonEscape(clock.edge) << "\"";
                    };
                    out << ", \"clock_replay\": {\"kind\": \"" << stop->kind
                        << "\", \"candidate_rounds\": " << stop->candidate_rounds
                        << ", \"tracked_bits\": " << stop->tracked_bits;
                    describe("", stop->sampling);
                    if (!stop->related.reg.empty())
                        describe("related_", stop->related);
                    if (!stop->driver_register.empty())
                        out << ", \"driver_register\": \"" << jsonEscape(stop->driver_register) << "\"";
                    if (!stop->driver_clock.empty())
                        out << ", \"driver_clock\": \"" << jsonEscape(stop->driver_clock) << "\", \"driver_event\": \""
                            << stop->driver_event << "\"";
                    if (stop->folded_gates)
                        out << ", \"folded_gates\": " << stop->folded_gates;
                    if (!stop->blocker.empty())
                        out << ", \"blocker\": \"" << stop->blocker << "\"";
                    if (!stop->driver_inputs.empty()) {
                        out << ", \"driver_inputs\": [";
                        bool first = true;
                        for (const auto& pin : stop->driver_inputs) {
                            out << (first ? "" : ", ") << "{\"role\": \"" << pin.role << "\", \"signal\": \""
                                << jsonEscape(pin.signal) << "\"";
                            first = false;
                            if (!pin.reg.empty())
                                out << ", \"register\": \"" << jsonEscape(pin.reg) << "\"";
                            if (!pin.clock.empty())
                                out << ", \"clock\": \"" << jsonEscape(pin.clock) << "\"";
                            if (!pin.event.empty())
                                out << ", \"event\": \"" << pin.event << "\"";
                            out << "}";
                        }
                        out << "]";
                    }
                    if (stop->driver_inputs_incomplete)
                        out << ", \"driver_inputs_incomplete\": true";
                    if (stop->failed_step)
                        out << ", \"failed_step\": " << stop->failed_step
                            << ", \"parent_edges\": " << stop->parent_edges;
                    if (const auto& cycle = stop->cycle)
                        out << ", \"cycle\": {\"start\": " << cycle->start << ", \"period\": " << cycle->period
                            << ", \"state_bits\": " << cycle->state_bits << ", \"reset\": \""
                            << jsonEscape(cycle->reset) << "\", \"reset_active\": " << cycle->reset_active << "}";
                    out << "}";
                }
                if (const auto advice = holdLimitAdvice(result); !advice.empty())
                    out << ", \"limit_advice\": \"" << jsonEscape(advice) << "\"";
                if (const auto& stop = result.resource_limit)
                    out << ", \"resource_limit\": {\"kind\": \"" << stop->kind << "\", \"phase\": \"" << stop->phase
                        << "\", \"limit\": " << stop->limit << ", \"budget\": " << stop->budget
                        << ", \"spent\": " << stop->spent << ", \"tracked_bits\": " << stop->tracked_bits
                        << ", \"peak_rings\": " << stop->peak_rings << "}";
                if (const auto& limit = result.step_limit) {
                    out << ", \"step_limit\": {\"phase\": \"" << limit->phase << "\", \"budget\": " << limit->budget
                        << ", \"max_steps\": " << limit->max_steps << ", \"spent\": " << limit->spent
                        << ", \"requested\": " << limit->requested << ", \"tracked_bits\": " << limit->tracked_bits;
                    if (limit->peak_rings)
                        out << ", \"peak_rings\": " << *limit->peak_rings;
                    out << "}";
                }
            };
            if (const auto& retry = hold.focused_retry)
                out << ", \"focused_retry\": {\"previous_budget\": " << retry->previous_budget
                    << ", \"budget\": " << retry->budget << ", \"rows\": " << retry->rows << "}";
            if (hold.direct_diagnostic)
                out << ", \"direct_diagnostic\": true";
            const auto writeWindow = [&](const auto& result) {
                if (const auto& w = result.capture_window) {
                    out << ", \"capture_window\": {\"source_bit\": \"" << jsonEscape(w->source_bit) << "\"";
                    if (!w->receiver_bit.empty())
                        out << ", \"receiver_bit\": \"" << jsonEscape(w->receiver_bit) << "\"";
                    if (w->control_only)
                        out << ", \"control_only\": true";
                    out << ", \"role\": \"" << (w->copy ? "copy" : "dependency") << "\", \"dest_clock\": \""
                        << jsonEscape(w->dest_clock) << "\""
                        << ", \"previous_clock_step\": "
                        << (w->previous_clock_step ? std::to_string(w->previous_clock_step) : "null")
                        << ", \"change_step\": " << (w->change_step ? std::to_string(w->change_step) : "null")
                        << ", \"capture_step\": " << result.trace.size() << "}";
                }
            };
            const auto writeWave = [&](const auto& wave) {
                if (wave && !wave->file.empty()) {
                    out << ", \"vcd\": \"" << jsonEscape(wave->file) << "\"";
                    if (wave->change_step)
                        out << ", \"vcd_change_step\": " << wave->change_step;
                    out << ", \"vcd_capture_step\": " << wave->steps.size();
                }
            };
            if (hold.periodic) {
                const auto& p = *hold.periodic;
                out << ", \"periodic\": {\"status\": \"" << p.status << "\", \"reason\": \"" << jsonEscape(p.reason)
                    << "\", \"original_edges\": \"" << p.original_edges << "\"";
                if (p.original_order_possible) {
                    out << ", \"source_period_ns\": " << periodText(p.source_period_ns)
                        << ", \"dest_period_ns\": " << periodText(p.dest_period_ns)
                        << ", \"cycle_edges\": " << p.cycle_edges
                        << ", \"original_order_possible\": " << (*p.original_order_possible ? "true" : "false");
                    limits(p);
                    list("assumptions", p.assumptions);
                    if (!p.trace.empty()) {
                        out << ", \"edges\": \"" << p.edges << "\"";
                        list("trace", p.trace);
                        writeWindow(p);
                        writeWave(p.waveform);
                    }
                }
                out << "}";
            }
            if (hold.async_control_cut)
                out << ", \"async_control_cut\": true";
            if (hold.mode_masked)
                out << ", \"mode_masked\": true";
            if (hold.receiver_invariant)
                out << ", \"receiver_invariant\": true";
            if (hold.reset_masked)
                out << ", \"reset_masked\": true";
            if (hold.reset_held)
                out << ", \"reset_held\": true";
            if (hold.reset_invariant)
                out << ", \"reset_invariant\": true";
            if (hold.completion_invariant)
                out << ", \"completion_invariant\": true";
            if (hold.settled_invariant)
                out << ", \"settled_invariant\": true";
            if (hold.source_invariant)
                out << ", \"source_invariant\": true";
            if (hold.path_exclusion)
                out << ", \"path_exclusion\": \"" << jsonEscape(hold.path_exclusion) << "\"";
            if (hold.settled_data_independent)
                out << ", \"settled_data_independent\": true";
            if (const auto& a = hold.arrival_probe) {
                out << ", \"arrival_probe\": {\"role\": \"" << a->role() << "\", \"trigger\": \""
                    << jsonEscape(a->trigger) << "\", \"source_bit\": \"" << jsonEscape(a->source_bit)
                    << "\", \"dest_bit\": \"" << jsonEscape(a->dest_bit) << "\", \"expression\": \""
                    << jsonEscape(a->expression) << "\", \"d\": \"" << a->d << "\"";
                if (!a->flipped_d.empty())
                    out << ", \"flipped_d\": \"" << a->flipped_d << "\"";
                out << ", \"order\": [";
                for (size_t i = 0; i < a->order.size(); ++i)
                    out << (i ? ", " : "") << a->order[i];
                out << "], \"fixed_inputs\": [";
                for (size_t i = 0; i < a->fixed_inputs.size(); ++i) {
                    const auto& input = a->fixed_inputs[i];
                    out << (i ? ", " : "") << "{\"signal\": \"" << jsonEscape(input.signal)
                        << "\", \"value\": " << int(input.value) << "}";
                }
                out << "]}";
            }
            if (!hold.copy_lanes.empty()) {
                out << ", \"copy_lanes\": [";
                bool first = true;
                for (const auto& lane : hold.copy_lanes) {
                    if (!first)
                        out << ", ";
                    first = false;
                    out << "{\"source_select\": \"" << jsonEscape(lane.source_select) << "\", \"dest_select\": \""
                        << jsonEscape(lane.dest_select) << "\", \"guarded\": " << (lane.guarded ? "true" : "false")
                        << "}";
                }
                out << "]";
            }
            if (!hold.invariant_bits.empty())
                list("invariant_bits", hold.invariant_bits);
            if (!hold.unsettled_inputs.empty())
                list("unsettled_inputs", hold.unsettled_inputs);
            list("assumptions", hold.assumptions);
            list("trace", hold.trace);
            writeWindow(hold);
            writeWave(hold.waveform);
            const auto startup = [&](const char* key, const HoldCheck::InitialStateReachability& reach) {
                out << ", \"" << key << "\": {";
                list("power_up", reach.power_up, true);
                list("reset_inputs", reach.reset_inputs);
                list("reset_edges", reach.reset_edges);
                list("release_state", reach.release_state);
                out << "}";
            };
            if (hold.initial_state_reachability)
                startup("initial_state_reachability", *hold.initial_state_reachability);
            if (const auto& fan = hold.fanout_check) {
                out << ", \"fanout_check\": {\"source\": \"" << jsonEscape(fan->source) << "\", \"stage\": \""
                    << jsonEscape(fan->stage) << "\", \"delayed_sampler\": \"" << jsonEscape(fan->delayed_sampler)
                    << "\", \"other_sampler\": \"" << jsonEscape(fan->other_sampler)
                    << "\", \"split_edge\": " << fan->split_edge
                    << ", \"old_value\": " << (fan->old_value ? "true" : "false");
                if (fan->delayedValue() != fan->old_value || fan->otherValue() == fan->old_value)
                    out << ", \"delayed_value\": " << (fan->delayedValue() ? "true" : "false")
                        << ", \"other_value\": " << (fan->otherValue() ? "true" : "false");
                startup("startup", fan->startup);
                list("assumptions", fan->assumptions);
                list("trace", fan->trace);
                out << "}";
            }
            if (const auto& dep = hold.dependency_check)
                out << ", \"dependency_check\": {\"source\": \"" << jsonEscape(dep->source)
                    << "\", \"source_select\": \"" << jsonEscape(dep->source_select) << "\", \"dest\": \""
                    << jsonEscape(dep->dest) << "\", \"dest_select\": \"" << jsonEscape(dep->dest_select) << "\"}";
            limits(hold);
            out << "}";
        }
        if (c.fifo_structure) {
            out << ", \"fifo_structure\": {\"instance\": \"" << jsonEscape(c.fifo_structure->instance_path)
                << "\", \"role\": \"" << jsonEscape(c.fifo_structure->role) << "\", \"gray_evidence\": \""
                << (c.fifo_structure->gray_proven ? "proven" : "named") << "\"}";
        } else {
            out << ", \"fifo_structure\": null";
        }

        out << "}";
        if (i + 1 < result_.crossings.size())
            out << ",";
        out << "\n";
    }
    out << "  ],\n";
    // Waiver-file entries that matched nothing in this run (stale or mistyped).
    out << "  \"unused_waivers\": [";
    for (size_t i = 0; i < result_.unused_waivers.size(); ++i) {
        const auto& w = result_.unused_waivers[i];
        out << (i ? ", " : "") << "{\"waiver_id\": \"" << jsonEscape(w.id) << "\", \"crossing\": \""
            << jsonEscape(w.crossing) << "\", \"pattern\": \"" << jsonEscape(w.pattern) << "\", \"reason\": \""
            << jsonEscape(w.reason) << "\", \"owner\": \"" << jsonEscape(w.owner) << "\"}";
    }
    out << "],\n";
    out << "  \"unused_clock_phases\": [";
    for (size_t i = 0; i < result_.unused_clock_phases.size(); ++i) {
        if (i)
            out << ", ";
        writePhase(out, result_.unused_clock_phases[i]);
    }
    out << "],\n";
    // Declaration-file entries that matched no eligible crossing in this run.
    out << "  \"unused_declarations\": [";
    for (size_t i = 0; i < result_.unused_declarations.size(); ++i) {
        const auto& d = result_.unused_declarations[i];
        out << (i ? ", " : "") << "{\"declaration_id\": \"" << jsonEscape(d.id) << "\", \"kind\": \""
            << jsonEscape(d.kind) << "\", \"signal\": \"" << jsonEscape(d.signal) << "\", \"crossing\": \""
            << jsonEscape(d.crossing) << "\", \"pattern\": \"" << jsonEscape(d.pattern) << "\", \"reason\": \""
            << jsonEscape(d.reason) << "\", \"owner\": \"" << jsonEscape(d.owner) << "\", \"date\": \""
            << jsonEscape(d.date) << "\"}";
    }
    out << "]\n";
    out << "}\n";
}

// Stream JSON into a raw-text script without copying an entire SoC report
// into the template. Neither a closing tag nor an HTML comment can start in it.
class ScriptJsonBuffer final : public std::streambuf {
public:
    explicit ScriptJsonBuffer(std::ostream& out) : out_(out) { setp(buffer_, buffer_ + sizeof(buffer_)); }

private:
    std::ostream& out_;
    char buffer_[8192];

    int sync() override {
        std::string_view rest(pbase(), static_cast<size_t>(pptr() - pbase()));
        while (!rest.empty()) {
            const auto pos = rest.find('<');
            if (pos == rest.npos)
                break;
            out_ << rest.substr(0, pos);
            rest.remove_prefix(pos + 1);
            if (rest.starts_with('/')) {
                out_ << "<\\/";
                rest.remove_prefix(1);
            } else
                out_ << "\\u003c";
        }
        out_ << rest;
        setp(buffer_, buffer_ + sizeof(buffer_));
        return out_ ? 0 : -1;
    }

    int_type overflow(int_type ch) override {
        if (sync() != 0)
            return traits_type::eof();
        if (!traits_type::eq_int_type(ch, traits_type::eof()))
            sputc(traits_type::to_char_type(ch));
        return traits_type::not_eof(ch);
    }
};

// Finding endpoints have already claimed their excerpts. Reserve space for
// their intermediate assignments before adding unrelated graph neighbours.
static void addDiagnosticPaths(RtlContext& rtl, const AnalysisResult& result, ViolationCategory category) {
    const auto& paths = *result.logic_paths;
    std::set<std::pair<std::string_view, std::string_view>> pairs;
    for (const auto& row : result.crossings)
        if (row.category == category)
            pairs.emplace(row.source_signal, row.dest_signal);
    if (pairs.empty())
        return;
    std::vector<bool> visited(paths.joins.size());
    std::vector<LogicPaths::Id> todo;
    for (const auto& edge : result.edges) {
        if (!edge.display_path || !edge.source || !edge.dest ||
            !pairs.contains({edge.source->hier_path, edge.dest->hier_path}))
            continue;
        const auto& routes = paths.routes(edge.display_path);
        if (routes.fork.replacement)
            todo.push_back(routes.fork.replacement);
        todo.push_back(routes.primary);
        while (!todo.empty()) {
            const auto id = todo.back();
            todo.pop_back();
            if (!(id & LogicPaths::branch)) {
                rtl.add(paths.steps[id - 1].location);
                continue;
            }
            const auto i = id ^ LogicPaths::branch;
            if (!visited[i]) {
                visited[i] = true;
                todo.push_back(paths.joins[i].second);
                todo.push_back(paths.joins[i].first);
            }
        }
    }
}

// Only a whole, fixed layout can translate flattened FF offsets into RTL indices.
static void writeBitLayout(std::ostream& out, const FFNode& ff) {
    if (!ff.variable || !ff.parts.empty() || ff.bitSpan() <= 0)
        return;
    const auto* type = &ff.variable->getType();
    uint64_t span = ff.bitSpan();
    std::vector<slang::ConstantRange> dimensions;
    while (type->isUnpackedArray() || (type->isPackedArray() && !type->isSimpleBitVector())) {
        if (!type->hasFixedRange())
            return;
        const auto range = type->getFixedRange();
        if (span % range.fullWidth())
            return;
        span /= range.fullWidth();
        dimensions.push_back(range);
        type = type->getArrayElementType();
    }
    if (!type->isSimpleBitVector() || !type->hasFixedRange() || type->getFixedRange().fullWidth() != span)
        return;
    auto write = [&](slang::ConstantRange range) { out << '[' << range.left << ',' << range.right << ']'; };
    if (dimensions.empty()) {
        out << ",\"packed\":";
    } else {
        out << ",\"dimensions\":[";
        for (size_t i = 0; i < dimensions.size(); ++i) {
            if (i)
                out << ',';
            write(dimensions[i]);
        }
        out << "],\"element_packed\":";
    }
    if (type->isScalar())
        out << "[]";
    else
        write(type->getFixedRange());
}

// A large mux cone often has thousands of edges with the same lane mapping.
// Store one table entry for each distinct selection, in first-use order.
struct DisplayBits {
    BitRoute primary, alternate;
    // Borrow from the immutable edge list. Equal examples and counts
    // alone can hide different permutations of the remaining lanes.
    const std::vector<BitRoute>& all;
    bool example(const BitRoute& route) const { return route == primary || route == alternate; }
    bool operator<(const DisplayBits& other) const {
        return std::tie(primary, alternate, all) < std::tie(other.primary, other.alternate, other.all);
    }
};

static void writeBitRoute(std::ostream& out, const BitRoute& bits) {
    const auto kind = bits.control      ? "control"
                      : bits.broadcast  ? "broadcast"
                      : bits.positional ? "aligned"
                                        : "dependency";
    out << "{\"source\":[" << bits.src_lo << ',' << bits.src_hi << "],\"dest\":[" << bits.dst_lo << ',' << bits.dst_hi
        << "],\"kind\":\"" << kind << '"';
    if (bits.control && bits.positional && bits.src_hi - bits.src_lo > 1)
        out << ",\"aligned\":true";
    auto repeat = [&](std::string_view name, int stride, int count) {
        if (stride)
            out << ",\"" << name << "\":{\"stride\":" << stride << ",\"count\":" << count
                << ",\"aligned\":" << (bits.word_aligned ? "true" : "false") << '}';
    };
    repeat("source_repeat", bits.source_stride, bits.sourceWords());
    repeat("repeat", bits.word_stride, bits.words());
    out << '}';
}

// Paths can be shared by distinct FFs. Use their positions in the node
// array for edge endpoints, including same-domain arcs absent from crossings.
static void writeIndexedRead(std::ostream& out, const IndexedRead& read) {
    out << ",\"indexed_read\":{\"direction\":\"" << (read.down ? "-:" : "+:") << "\",\"declared\":[" << read.left << ','
        << read.right << "],\"elements\":" << read.elements << ",\"element_bits\":" << read.element_bits
        << ",\"index_base\":" << read.base << ",\"variable_mask\":" << read.variable << ",\"offsets\":[";
    // Synthesis can lower a down-select to (index + 1) - width.
    // An intermediate with more varying bits can expose extra mux inputs.
    auto intermediate = [&](int64_t index, int64_t start) {
        const int64_t high = index + int64_t(read.down);
        const int64_t low = high - (read.down ? read.elements : 0);
        return std::array{high, low, low - std::min(read.left, read.right), start};
    };
    const auto first = intermediate(read.base, read.packedStart(read.base));
    std::array<uint64_t, 4> changes{};
    read.visit([&](int64_t index, int64_t start) {
        if (uint64_t(index) != read.base)
            out << ',';
        out << start * read.element_bits;
        const auto values = intermediate(index, start);
        for (size_t i = 0; i < values.size(); ++i)
            changes[i] |= uint64_t(values[i] ^ first[i]);
        return true;
    });
    const bool review =
        std::ranges::any_of(changes, [&](uint64_t mask) { return std::popcount(mask) > std::popcount(read.variable); });
    out << "],\"review_arithmetic\":" << (review ? "true" : "false") << '}';
}

static void writeNetwork(std::ostream& out, const AnalysisResult& result, RtlContext* rtl) {
    std::unordered_map<const FFNode*, size_t> index;
    index.reserve(result.ff_nodes.size());
    if (rtl && result.logic_paths) {
        addDiagnosticPaths(*rtl, result, ViolationCategory::Violation);
        addDiagnosticPaths(*rtl, result, ViolationCategory::Caution);
    }
    auto field = [&](const char* key, const std::string& value) {
        if (!value.empty())
            out << ",\"" << key << "\":\"" << ReportGenerator::jsonEscape(value) << "\"";
    };
    out << "{\"nodes\":[";
    for (const auto& ff : result.ff_nodes) {
        if (!index.empty())
            out << ',';
        index.emplace(ff.get(), index.size());
        out << "{\"name\":\"" << ReportGenerator::jsonEscape(ff->hier_path) << "\",\"width\":" << ff->bitSpan();
        if (ff->storage_bits && ff->storage_depth)
            out << ",\"storage_depth\":" << ff->storage_depth;
        slang::SourceLocation traceSite;
        if (result.logic_paths) {
            writeBitLayout(out, *ff);
            const auto& gaps = result.logic_paths->incomplete;
            if (auto it = gaps.find(ff->hier_path); it != gaps.end()) {
                writeTraceIssues(out, it->second.issues);
                traceSite = it->second.site;
            }
        }
        if (ff->domain) {
            field("domain", ff->domain->canonical_name);
            field("edge", edgeName(ff->domain->edge));
        }
        field("clock", ff->clock_path);
        if (const auto* reset = ff->reset) {
            field("reset", reset->hier_path);
            out << ",\"reset_async\":" << (reset->is_async ? "true" : "false");
            field("reset_polarity", reset->polarity == ResetSignal::Polarity::ActiveLow ? "active_low" : "active_high");
        }
        if (const auto* sm = result.sourceManager) {
            const auto site = [&](slang::SourceLocation loc, const char* prefix) {
                if (!loc.valid())
                    return false;
                const std::string name(sm->getFileName(loc));
                if (name.empty())
                    return false;
                if (rtl)
                    rtl->add(loc);
                out << prefix << "\"file\":\"" << ReportGenerator::jsonEscape(commoncli::reportPath(name))
                    << "\",\"line\":" << sm->getLineNumber(loc) << ",\"column\":" << sm->getColumnNumber(loc);
                return true;
            };
            site(ff->location, ",");
            if (site(traceSite, ",\"trace_site\":{"))
                out << '}';
            // A graph node identifies one FF even when its name is shared.
            if (rtl) {
                bool any = false;
                for (const auto loc : possibleWrites(*ff)) {
                    if (site(loc, any ? ",{" : ",\"writes\":[{")) {
                        out << '}';
                        any = true;
                    }
                }
                if (any)
                    out << ']';
            }
        }
        out << '}';
    }
    out << "],\"edges\":[";
    const auto* paths = result.logic_paths.get();
    // Retain the shared path fragments reachable from displayed edges. A
    // positive ID names a step, a negative ID concatenates two fragments.
    std::vector<LogicPaths::Id> used, pairs;
    std::map<DisplayBits, size_t> bitIds;
    std::vector<const DisplayBits*> mappings;
    std::vector<size_t> edgeBits;
    std::vector<std::pair<size_t, const LogicPaths::Routes*>> extraPaths;
    std::vector<int32_t> steps(paths ? paths->steps.size() : 0), joins(paths ? paths->joins.size() : 0);
    auto reference = [&](LogicPaths::Id id) {
        if (id & LogicPaths::branch) {
            auto& ref = joins[id ^ LogicPaths::branch];
            if (!ref) {
                pairs.push_back(id ^ LogicPaths::branch);
                ref = -int32_t(pairs.size());
            }
            return ref;
        }
        auto& ref = steps[id - 1];
        if (!ref) {
            used.push_back(id - 1);
            ref = int32_t(used.size());
        }
        return ref;
    };
    bool first = true;
    for (const auto& edge : result.edges) {
        const auto src = index.find(edge.source), dst = index.find(edge.dest);
        if (src == index.end() || dst == index.end())
            continue;
        if (!first)
            out << ',';
        first = false;
        int flags = edge.control_only | (edge.has_comb_logic << 1) | (edge.mux_select << 2) | (edge.reconvergent << 3);
        // A mux select can be buried behind a data-looking RHS net.
        if (std::ranges::any_of(edge.bit_routes, &BitRoute::control))
            flags |= std::ranges::all_of(edge.bit_routes, &BitRoute::control) ? 16 : 32;
        if (paths && edge.display_partial)
            flags |= 64;
        out << '[' << src->second << ',' << dst->second << ',' << flags;
        if (paths) {
            edgeBits.push_back(SIZE_MAX);
            const auto* routes = edge.display_path ? &paths->routes(edge.display_path) : nullptr;
            if (!edge.bit_routes.empty()) {
                // A limit on ordered RTL paths need not discard FF pin evidence.
                const auto& primary = routes ? routes->bits : edge.bit_routes.front();
                DisplayBits bits{primary, routes ? routes->alternate : primary, edge.bit_routes};
                const auto [entry, fresh] = bitIds.try_emplace(bits, mappings.size());
                if (fresh)
                    mappings.push_back(&entry->first);
                edgeBits.back() = entry->second;
                if (routes && bits.all.size() > (bits.primary == bits.alternate ? 1u : 2u))
                    extraPaths.emplace_back(edgeBits.size() - 1, routes);
            }
            if (routes) {
                out << ',' << reference(routes->primary);
                if (routes->fork.replacement)
                    out << ',' << reference(routes->fork.prefix) << ',' << reference(routes->fork.replacement);
            }
        }
        out << ']';
    }
    out << ']';
    if (paths) {
        out << ",\"edge_bits\":[";
        for (size_t i = 0; i < edgeBits.size(); ++i) {
            if (i)
                out << ',';
            if (edgeBits[i] == SIZE_MAX)
                out << "null";
            else
                out << edgeBits[i];
        }
        out << "],\"bit_maps\":[";
        for (size_t i = 0; i < mappings.size(); ++i) {
            const auto& mapping = *mappings[i];
            if (i)
                out << ',';
            out << "{\"count\":" << mapping.all.size() << ",\"primary\":";
            writeBitRoute(out, mapping.primary);
            if (mapping.primary != mapping.alternate) {
                out << ",\"alternate\":";
                writeBitRoute(out, mapping.alternate);
            }
            bool more = false;
            for (const auto& route : mapping.all) {
                if (mapping.example(route))
                    continue;
                out << (more ? "," : ",\"more\":[");
                writeBitRoute(out, route);
                more = true;
            }
            if (more)
                out << ']';
            out << '}';
        }
        out << ']';
        // FF pairs can share a permutation while passing through different
        // signals. Store the additional paths by edge, in bit_maps.more order.
        if (!extraPaths.empty()) {
            out << ",\"more_paths\":{";
            std::vector<LogicPaths::Id> refs;
            bool comma = false;
            for (auto [i, routes] : extraPaths) {
                if (comma)
                    out << ',';
                comma = true;
                out << '"' << i << "\":";
                if (routes->witnesses.empty()) {
                    out << reference(routes->primary);
                    continue;
                }
                refs.clear();
                const auto& mapping = *mappings[edgeBits[i]];
                for (size_t j = 0; j < mapping.all.size(); ++j)
                    if (!mapping.example(mapping.all[j]))
                        refs.push_back(routes->witnesses.at(j));
                auto ref = [&](LogicPaths::Id id) { return id ? reference(id) : 0; };
                if (!refs.empty() && std::ranges::all_of(refs, [&](auto id) { return id == refs.front(); }))
                    out << ref(refs.front());
                else {
                    out << '[';
                    for (size_t j = 0; j < refs.size(); ++j) {
                        if (j)
                            out << ',';
                        out << ref(refs[j]);
                    }
                    out << ']';
                }
            }
            out << '}';
        }
        out << ",\"joins\":[";
        // Referencing a child may grow pairs. Use indices instead of recursion.
        for (size_t i = 0; i < pairs.size(); ++i) {
            const auto [a, b] = paths->joins[pairs[i]];
            if (i)
                out << ',';
            out << reference(a) << ',' << reference(b);
        }
        out << ']';
        out << ",\"steps\":[";
        for (size_t i = 0; i < used.size(); ++i) {
            const auto& step = paths->steps[used[i]];
            if (i)
                out << ',';
            out << "{\"name\":\"" << ReportGenerator::jsonEscape(step.name) << "\",\"op\":\""
                << ReportGenerator::jsonEscape(step.op) << '"';
            if (step.control)
                out << ",\"control\":true";
            if (step.possible)
                out << ",\"possible\":true";
            if (!step.write_guard.empty())
                out << ",\"write_guard\":{\"signal\":\"" << ReportGenerator::jsonEscape(step.write_guard)
                    << "\",\"value\":1}";
            if (const auto w = paths->indexed_reads.find(used[i] + 1); w != paths->indexed_reads.end())
                writeIndexedRead(out, w->second);
            if (const auto* sm = result.sourceManager; sm && step.location.valid()) {
                const std::string file(sm->getFileName(step.location));
                if (!file.empty()) {
                    field("file", commoncli::reportPath(file));
                    out << ",\"line\":" << sm->getLineNumber(step.location)
                        << ",\"column\":" << sm->getColumnNumber(step.location);
                    if (rtl)
                        rtl->add(step.location);
                }
            }
            out << '}';
        }
        out << "],\"path_limited\":" << (paths->limited ? "true" : "false");
    }
    out << '}';
}

bool ReportGenerator::generateNetworkJSON(const std::filesystem::path& output_path) const {
    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    writeNetwork(out, result_, nullptr);
    out << '\n';
    return finishWrite(out);
}

bool ReportGenerator::generateHTML(const std::filesystem::path& output_path, const std::string& top_module,
                                   bool results_first, bool rtl_context) const {
    std::optional<RtlContext> rtl;
    if (rtl_context)
        rtl.emplace(result_.sourceManager);
    std::string title;
    for (char c : top_module.empty() ? std::string("CDC analysis") : top_module) {
        switch (c) {
        case '&':
            title += "&amp;";
            break;
        case '<':
            title += "&lt;";
            break;
        case '>':
            title += "&gt;";
            break;
        case '"':
            title += "&quot;";
            break;
        case '\'':
            title += "&#39;";
            break;
        default:
            title += c;
            break;
        }
    }

    std::ofstream out(output_path);
    if (!out.is_open())
        return false;

    // Scan only the template. Marker-like text in the design name or
    // embedded data must never trigger another substitution.
    std::string_view html(CDC_HTML_TEMPLATE);
    while (!html.empty()) {
        const auto begin = html.find("{{");
        if (begin == html.npos)
            break;
        const auto end = html.find("}}", begin + 2);
        if (end == html.npos)
            break;
        out << html.substr(0, begin);
        const auto marker = html.substr(begin, end + 2 - begin);
        if (marker == "{{INITIAL_VIEW}}")
            out << (results_first ? "results" : "network");
        else if (marker == "{{TOP_MODULE}}")
            out << title;
        else if (marker == "{{RTL_CONTEXT}}") {
            if (rtl)
                rtl->writeScript(out);
        } else if (marker == "{{JSON_DATA}}" || marker == "{{NETWORK_DATA}}") {
            ScriptJsonBuffer buffer(out);
            std::ostream json(&buffer);
            if (marker == "{{JSON_DATA}}")
                writeJSON(json, rtl ? &*rtl : nullptr);
            else
                writeNetwork(json, result_, rtl ? &*rtl : nullptr);
            if (!json.flush())
                return false;
        } else
            out << marker;
        html.remove_prefix(end + 2);
    }
    out << html;
    return finishWrite(out);
}

bool ReportGenerator::generateSDC(const std::filesystem::path& output_path) const {
    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    out << "# Auto-generated CDC constraints by svlens cdc\n";
    out << "# " << result_.crossings.size() << " crossing(s)\n";
    out << "# No executable timing constraints are emitted. Review CDC structure,\n";
    out << "# cell/pin selectors, clock periods, and physical timing before using suggestions.\n\n";

    for (auto& c : result_.crossings) {
        if (c.category == ViolationCategory::Waived) {
            out << "# WAIVED: " << c.id << " " << c.source_signal << " -> " << c.dest_signal
                << "; a CDC waiver is not a timing exception.\n";
        } else if (c.declaration) {
            out << "# DECLARED: " << c.id << " " << c.source_signal << " -> " << c.dest_signal << "; declared "
                << c.declaration->kind << " by " << c.declaration->id
                << "; a CDC declaration is not a timing exception.\n";
        } else if (c.rule == "Ac_cdc15") {
            out << "# WARNING: data-hold not verified " << c.id << " " << c.source_signal << " -> " << c.dest_signal
                << "; a delay limit does not keep the payload unchanged.\n";
        } else if (c.category == ViolationCategory::Violation) {
            out << "# WARNING: unsynchronized crossing " << c.id << " " << c.source_signal << " -> " << c.dest_signal
                << "; add synchronization before considering timing exceptions.\n";
        } else if (c.sync_type != SyncType::None) {
            const auto period =
                c.dest_domain && c.dest_domain->source ? c.dest_domain->source->period_ns : std::nullopt;
            if (period && std::isfinite(*period) && *period > 0) {
                out << "# REVIEW: set_max_delay " << *period << " -from [get_cells {" << c.source_signal << "}]"
                    << " -to [get_cells {" << c.dest_signal << "}]" << "  ;# SYNCED: " << c.id << "\n";
            } else {
                out << "# REVIEW: SYNCED " << c.id << " " << c.source_signal << " -> " << c.dest_signal
                    << "; destination period unavailable, so no delay is guessed.\n";
            }
        } else {
            out << "# REVIEW: " << c.id << " " << c.source_signal << " -> " << c.dest_signal
                << "; no timing exception is inferred.\n";
        }
    }
    return finishWrite(out);
}

// Sanitize a hierarchical name into a SystemVerilog identifier. Used for
// generated property names (e.g. "VIOLATION-1" -> "VIOLATION_1") where
// every char that is not alphanumeric or underscore is replaced. SV
// identifiers cannot begin with a digit, so a leading-digit result is
// prefixed with '_'.
static std::string svaSanitize(const std::string& s) {
    std::string r;
    r.reserve(s.size() + 1);
    for (char c : s) {
        const bool isAlnum = (c >= 'a' && c <= 'z') ||
                             (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') ||
                             c == '_';
        r.push_back(isAlnum ? c : '_');
    }
    if (!r.empty() && r.front() >= '0' && r.front() <= '9')
        r.insert(r.begin(), '_');
    return r;
}

// Sanitize a hierarchical signal path so it can be embedded inside an SVA
// expression like `$stable(<expr>)`. Strips leading dots that the analyzer
// may emit when a top-module prefix is missing -- a leading-dot expression
// is rejected by SystemVerilog parsers. Returns true via `out` only when
// the resulting path uses characters that are valid in a hierarchical
// reference (alnum, '_', '$', '.', '[', ']'). Anything else (whitespace,
// operators) means we cannot recover a safe reference and the caller
// should skip the runtime property.
static bool svaExpressionSafe(const std::string& s, std::string& out) {
    out.clear();
    size_t i = 0;
    while (i < s.size() && s[i] == '.') ++i; // strip leading dots
    if (i == s.size())
        return false;
    out.assign(s, i, std::string::npos);
    for (char c : out) {
        const bool isAlnum = (c >= 'a' && c <= 'z') ||
                             (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') ||
                             c == '_';
        const bool isPathChar = c == '.' || c == '[' || c == ']' || c == '$';
        if (!isAlnum && !isPathChar)
            return false;
    }
    return true;
}

static const std::string& svaSignalPath(const FFNode& ff) {
    return ff.declared_path.empty() ? ff.hier_path : ff.declared_path;
}

static const std::string& svaResetPath(const ResetSignal& reset) {
    return reset.declared_path.empty() ? reset.hier_path : reset.declared_path;
}

// When a clock edge copies every bit of `stage` (FFNode::copy_conditions),
// as an SVA expression of values sampled at that edge: empty for every edge,
// nullopt when it cannot be stated. An alternative naming a path that is not
// a safe expression is left out, which only narrows when the check applies.
static std::optional<std::string> svaCopyCondition(const FFNode& stage) {
    std::vector<std::string> alternatives;
    for (const auto& levels : stage.copy_conditions) {
        if (levels.empty())
            return std::string{};
        std::string all;
        bool safe = true;
        for (const auto& level : levels) {
            std::string signal;
            safe = svaExpressionSafe(level.path, signal);
            if (!safe)
                break;
            all += (all.empty() ? "" : " && ") + (level.high ? signal : "!" + signal);
        }
        if (safe)
            alternatives.push_back(std::move(all));
    }
    if (alternatives.empty())
        return std::nullopt;
    if (alternatives.size() == 1)
        return alternatives.front();
    std::string any;
    for (const auto& alternative : alternatives)
        any += (any.empty() ? "(" : " || (") + alternative + ")";
    return "(" + any + ")";
}

static std::vector<std::string> svaUniqueIds(const std::vector<CrossingReport>& crossings) {
    std::vector<std::string> names;
    names.reserve(crossings.size());
    std::unordered_set<std::string> used;
    for (const auto& crossing : crossings) {
        const auto base = svaSanitize(crossing.id);
        std::string name = base;
        for (size_t suffix = 2; used.count(name) > 0; ++suffix)
            name = base + "_dup" + std::to_string(suffix);
        used.insert(name);
        names.push_back(std::move(name));
    }
    return names;
}

static std::optional<SvaSyncAssertion> svaSyncAssertion(const ReportIndex& index, const CrossingReport& crossing,
                                                        const std::string& safe_id) {
    if ((crossing.category != ViolationCategory::Info && crossing.category != ViolationCategory::Caution) ||
        !isFlopChainSync(crossing.sync_type) || !crossing.dest_domain || !crossing.dest_domain->source)
        return std::nullopt;

    // The chain's counted length: sync_stages, or the length a two_ff or
    // three_ff label implies when no count was recorded.
    const int defaultStages = crossing.sync_type == SyncType::TwoFF     ? 2
                              : crossing.sync_type == SyncType::ThreeFF ? 3
                                                                        : 0;
    const size_t stageCount = static_cast<size_t>(std::max(crossing.sync_stages.value_or(defaultStages), 0));
    if (stageCount < 2)
        return std::nullopt;
    SvaSyncAssertion assertion;

    const auto* first = index.unique(crossing.dest_signal);
    if (!first || first->domain != crossing.dest_domain || first->declared_path.empty() ||
        !svaExpressionSafe(first->clock_path, assertion.clock))
        return std::nullopt;

    // The assertion covers the counted chain up to the first stage it cannot
    // state as a transfer: one that is not a pure capture (an enable, logic
    // on the data, a later write overriding part of the copy), one whose
    // copy depends on a condition svlens cannot state (a case item, a
    // multi-bit or compound condition), a width change, an unpacked array
    // (no flop is equal to a whole one), a fan-out, an
    // unnamed or unsafe path, or a loop back (a self-shift register's own
    // edge, a ring). A synchronous reset or clear is stated: the transfer is
    // checked on the edges where it is inactive (the antecedent), as the
    // asynchronous reset disables the check. The stages before it still
    // transfer, so they keep their check; fewer than two stages is none. The
    // label always names the chain's length, so the id suffix never
    // contradicts sync_stages; generateSVA() says in a comment when fewer
    // stages are asserted.
    std::vector<std::string> resetConditions;
    std::vector<std::string> copyConditions;
    const FFNode* prior = first;
    std::vector<const FFNode*> stages{first};
    while (stages.size() < stageCount) {
        const FFNode* next = index.successor(prior);
        if (!next || std::find(stages.begin(), stages.end(), next) != stages.end() || next->declared_path.empty() ||
            next->width <= 0 || prior->width != next->width || prior->storage_bits || next->storage_bits ||
            !next->plain_capture)
            break;
        const auto copies = svaCopyCondition(*next);
        std::string priorExpr;
        std::string nextExpr;
        std::string reset;
        if (!copies || !svaExpressionSafe(svaSignalPath(*prior), priorExpr) ||
            !svaExpressionSafe(svaSignalPath(*next), nextExpr) ||
            (next->reset && !svaExpressionSafe(svaResetPath(*next->reset), reset)))
            break;
        assertion.stage_pairs.emplace_back(std::move(priorExpr), std::move(nextExpr));
        if (!copies->empty() &&
            std::find(copyConditions.begin(), copyConditions.end(), *copies) == copyConditions.end())
            copyConditions.push_back(*copies);
        if (next->reset) {
            const std::string active = next->reset->polarity == ResetSignal::Polarity::ActiveLow ? "!" + reset : reset;
            if (std::find(resetConditions.begin(), resetConditions.end(), active) == resetConditions.end())
                resetConditions.push_back(active);
        }
        stages.push_back(next);
        prior = next;
    }
    if (stages.size() < 2)
        return std::nullopt;
    assertion.chain_stages = stageCount;
    assertion.label = "cdc_" + safe_id + "_" + std::to_string(stageCount) + "ff";
    for (size_t i = 0; i < resetConditions.size(); ++i) {
        if (i)
            assertion.disable_condition += " || ";
        assertion.disable_condition += resetConditions[i];
    }
    for (size_t i = 0; i < copyConditions.size(); ++i) {
        if (i)
            assertion.antecedent += " && ";
        assertion.antecedent += copyConditions[i];
    }
    return assertion;
}

static std::optional<SvaFifoGrayAssertion>
svaFifoGrayAssertion(const ReportIndex& index, const CrossingReport& crossing, const std::string& safe_id) {
    if ((crossing.category != ViolationCategory::Info && crossing.category != ViolationCategory::Caution) ||
        crossing.sync_type == SyncType::None || !crossing.source_domain || !crossing.source_domain->source)
        return std::nullopt;

    const auto* source = index.unique(crossing.source_signal);
    if (!source || source->domain != crossing.source_domain || source->primitive_name != "prim_fifo_async" ||
        source->width < 2 || !source->reset || !source->reset->is_async ||
        source->reset->polarity != ResetSignal::Polarity::ActiveLow)
        return std::nullopt;

    const auto dot = source->hier_path.rfind('.');
    if (dot == std::string::npos)
        return std::nullopt;
    const auto leaf = source->hier_path.substr(dot + 1);
    const auto fifoPrefix = source->hier_path.substr(0, dot);
    const auto& emittedSource = svaSignalPath(*source);
    const auto emittedDot = emittedSource.rfind('.');
    if (emittedDot == std::string::npos)
        return std::nullopt;
    const auto emittedPrefix = emittedSource.substr(0, emittedDot);
    std::string syncPrefix;
    std::string expectedReset;
    std::string expectedClock;
    if (leaf == "fifo_wptr_gray_q") {
        syncPrefix = fifoPrefix + ".sync_wptr.";
        expectedReset = ".rst_wr_ni";
        expectedClock = emittedPrefix + ".clk_wr_i";
    } else if (leaf == "fifo_rptr_gray_q") {
        syncPrefix = fifoPrefix + ".sync_rptr.";
        expectedReset = ".rst_rd_ni";
        expectedClock = emittedPrefix + ".clk_rd_i";
    } else {
        return std::nullopt;
    }
    if (!crossing.dest_signal.starts_with(syncPrefix) || !source->reset->hier_path.ends_with(expectedReset))
        return std::nullopt;

    SvaFifoGrayAssertion assertion;
    assertion.label = "cdc_" + safe_id + "_fifo_gray";
    if (!svaExpressionSafe(expectedClock, assertion.clock) ||
        !svaExpressionSafe(svaResetPath(*source->reset), assertion.reset) ||
        !svaExpressionSafe(emittedSource, assertion.signal))
        return std::nullopt;
    return assertion;
}

static std::optional<SvaFifoTransferAssertion>
svaFifoTransferAssertion(const ReportIndex& index, const CrossingReport& crossing, const std::string& safe_id) {
    if (!crossing.fifo_transfer_contract)
        return std::nullopt;
    const auto gray = svaFifoGrayAssertion(index, crossing, safe_id);
    if (!gray)
        return std::nullopt;
    const auto& contract = *crossing.fifo_transfer_contract;
    const auto expectedPointer =
        contract.instance_path + (contract.write_pointer ? ".fifo_wptr_gray_q" : ".fifo_rptr_gray_q");
    if (contract.instance_path.empty() || crossing.source_signal != expectedPointer)
        return std::nullopt;

    SvaFifoTransferAssertion assertion;
    assertion.label = "cdc_" + safe_id + "_fifo_no_step";
    assertion.clock = gray->clock;
    assertion.reset = gray->reset;
    assertion.pointer = gray->signal;
    const auto emittedDot = gray->signal.rfind('.');
    if (emittedDot == std::string::npos)
        return std::nullopt;
    const auto emittedPrefix = gray->signal.substr(0, emittedDot);
    if (!svaExpressionSafe(emittedPrefix + (contract.write_pointer ? ".wvalid_i" : ".rvalid_o"), assertion.valid) ||
        !svaExpressionSafe(emittedPrefix + (contract.write_pointer ? ".wready_o" : ".rready_i"), assertion.ready))
        return std::nullopt;
    return assertion;
}

static std::optional<SvaReqAckAssertion> svaReqAckAssertion(const ReportIndex& index, const CrossingReport& crossing,
                                                            const std::string& safe_id) {
    if ((crossing.category != ViolationCategory::Info && crossing.category != ViolationCategory::Caution) ||
        crossing.sync_type != SyncType::Handshake || !crossing.source_domain || !crossing.dest_domain ||
        !crossing.dest_domain->source)
        return std::nullopt;

    const auto* source = index.unique(crossing.source_signal);
    const auto* dest = index.unique(crossing.dest_signal);
    if (!source || !dest || source->domain != crossing.source_domain || dest->domain != crossing.dest_domain ||
        source->primitive_name != "prim_sync_reqack" || source->width != 1 || dest->width != 1 || !source->reset ||
        !dest->reset || !source->reset->is_async || !dest->reset->is_async ||
        source->reset->polarity != ResetSignal::Polarity::ActiveLow ||
        dest->reset->polarity != ResetSignal::Polarity::ActiveLow)
        return std::nullopt;

    constexpr std::string_view sourceLeaf = ".src_req_q";
    if (!source->hier_path.ends_with(sourceLeaf))
        return std::nullopt;
    const auto prefix = source->hier_path.substr(0, source->hier_path.size() - sourceLeaf.size());
    const auto& emittedSource = svaSignalPath(*source);
    if (!emittedSource.ends_with(sourceLeaf))
        return std::nullopt;
    const auto emittedPrefix = emittedSource.substr(0, emittedSource.size() - sourceLeaf.size());
    if (source->reset->hier_path != prefix + ".rst_src_ni" ||
        !dest->hier_path.starts_with(prefix + ".req_sync.u_sync_1.") || !dest->reset->hier_path.ends_with(".rst_ni"))
        return std::nullopt;

    auto hasAlias = [&](const std::string& from, const std::string& to) {
        const auto it = index.clocks.directed_aliases.find(from);
        return it != index.clocks.directed_aliases.end() &&
               std::find(it->second.begin(), it->second.end(), to) != it->second.end();
    };
    const auto firstReset = prefix + ".req_sync.rst_ni";
    if (!hasAlias(prefix + ".rst_dst_ni", firstReset) || !hasAlias(firstReset, dest->reset->hier_path))
        return std::nullopt;

    SvaReqAckAssertion assertion;
    assertion.label = "cdc_" + safe_id + "_ack_requires_req";
    if (!svaExpressionSafe(emittedPrefix + ".clk_dst_i", assertion.clock) ||
        !svaExpressionSafe(emittedPrefix + ".rst_dst_ni", assertion.reset) ||
        !svaExpressionSafe(emittedPrefix + ".dst_req_o", assertion.request) ||
        !svaExpressionSafe(emittedPrefix + ".dst_ack_i", assertion.acknowledgment))
        return std::nullopt;
    return assertion;
}

static std::optional<SvaReqAckDataAssertion> svaReqAckDataAssertion(const CrossingReport& crossing,
                                                                    const std::string& safe_id) {
    if (crossing.category != ViolationCategory::Caution || crossing.sync_type != SyncType::Handshake ||
        crossing.rule != "Ac_cdc01" || !crossing.reqack_data_contract || !crossing.source_domain ||
        !crossing.dest_domain || crossing.source_domain->isSameDomain(*crossing.dest_domain))
        return std::nullopt;
    const auto& contract = *crossing.reqack_data_contract;
    if (contract.instance_path.empty() || contract.width == 0)
        return std::nullopt;
    const auto& prefix = contract.instance_path;
    if (contract.src_to_dst) {
        if (crossing.source_signal != prefix + ".src_req_i" || crossing.dest_signal != prefix + ".dst_req_o")
            return std::nullopt;
    } else if (crossing.source_signal != prefix + ".dst_ack_i" || crossing.dest_signal != prefix + ".src_ack_o") {
        return std::nullopt;
    }

    SvaReqAckDataAssertion assertion;
    assertion.src_to_dst = contract.src_to_dst;
    assertion.label = "cdc_" + safe_id + (contract.src_to_dst ? "_data_hold_src2dst" : "_data_hold_dst2src");
    if (!svaExpressionSafe(prefix + ".clk_src_i", assertion.clock) ||
        !svaExpressionSafe(prefix + ".rst_src_ni", assertion.reset) ||
        !svaExpressionSafe(prefix + ".src_req_i", assertion.request) ||
        !svaExpressionSafe(prefix + ".src_ack_o", assertion.acknowledgment) ||
        !svaExpressionSafe(prefix + (contract.src_to_dst ? ".data_i" : ".data_o"), assertion.data))
        return std::nullopt;
    return assertion;
}

bool ReportGenerator::generateSVA(const std::filesystem::path& output_path,
                                  const std::string& top_module) const {
    std::ofstream out(output_path);
    if (!out.is_open() || out.fail())
        return false;
    out << "// =====================================================================\n";
    out << "// svlens CDC analysis -- auto-generated SVA file\n";
    if (!top_module.empty())
        out << "// Top:        " << top_module << "\n";
    out << "// Crossings:  " << result_.crossings.size() << "\n";
    out << "// Note: flop-chain (_<N>ff) assertions check sampled stage transfer only;\n";
    out << "//       N is the chain's sync_stages. Where a stage cannot be stated as a\n";
    out << "//       plain transfer, the stages before it are checked, as the comment\n";
    out << "//       above that assertion says. Stages with a synchronous reset or\n";
    out << "//       clear are checked on clock edges where it is inactive (the\n";
    out << "//       antecedent before |=>).\n";
    out << "//       prim_fifo_async Gray assertions check pointer encoding only.\n";
    out << "//       prim_fifo_async transfer assertions check pointer hold without a transfer.\n";
    out << "//       prim_sync_reqack ACK assertions check an integration contract.\n";
    out << "//       prim_sync_reqack_data data-hold assertions check caller data stability.\n";
    out << "//       They do not prove metastability resolution or CDC safety.\n";
    out << "//       Bind scope and hierarchical references must be reviewed.\n";
    out << "// =====================================================================\n\n";
    out << "module svlens_cdc_assertions;\n\n";

    const auto ids = svaUniqueIds(result_.crossings);
    const ReportIndex index(result_, true);
    for (size_t i = 0; i < result_.crossings.size(); ++i) {
        const auto& c = result_.crossings[i];
        const auto& id_safe = ids[i];
        const char* category = categoryToString(c.category);
        const char* severity = severityToString(c.severity);
        const char* sync_type = syncTypeToString(c.sync_type);
        const std::string& src_clk = (c.source_domain && c.source_domain->source)
            ? c.source_domain->source->name : std::string("<unknown>");
        const std::string& dst_clk = (c.dest_domain && c.dest_domain->source)
            ? c.dest_domain->source->name : std::string("<unknown>");

        out << "// ----------------------------------------------------------------\n";
        out << "// Crossing  : " << c.id << "\n";
        out << "// Category  : " << category << "\n";
        out << "// Severity  : " << severity << "\n";
        out << "// Rule      : " << (c.rule.empty() ? std::string("-") : c.rule) << "\n";
        out << "// Source    : " << c.source_signal << "  (" << src_clk << ")\n";
        out << "// Dest      : " << c.dest_signal   << "  (" << dst_clk << ")\n";
        out << "// Sync type : " << sync_type << "\n";
        if (c.hold_check) {
            if (c.hold_check->path_exclusion)
                out << "// CDC path  : excluded";
            else if (const auto proof = holdProof(*c.hold_check);
                     !proof.kind.empty() && !c.hold_check->capture_interval)
                out << "// " << proof.label;
            else
                out << "// Data-hold : " << holdStatusToString(c.hold_check->status);
            out << ". " << c.hold_check->reason << "\n";
            writeHoldLimits(out, *c.hold_check, "// ");
            if (c.hold_check->initial_state_reachability || c.hold_check->fanout_check || c.hold_check->periodic)
                writeHoldEvidence(out, *c.hold_check, "// ", "//   ", jsonEscape);
        }
        if (c.waiver)
            out << "// Waiver    : " << waiverSummary(*c.waiver) << "\n";
        if (c.declaration)
            out << "// Declaration: " << declarationSummary(*c.declaration) << "\n";
        if (!c.rationale.empty())
            out << "// Rationale : " << c.rationale << "\n";
        out << "// ----------------------------------------------------------------\n";

        if (c.delivery_check) {
            out << "// Review the transfer contract and trace in cdc_report.json.\n\n";
            continue;
        }
        if (c.category == ViolationCategory::Violation && c.sync_type == SyncType::None) {
            // Unsynchronized crossing: emit a cover property documenting the
            // glitch surface. Cover (not assert) so simulation does not
            // false-fail on legitimate async toggling -- the cover hits when
            // the source signal toggles within a single dst_clk window.
            //
            // The expression body must be a valid SV hierarchical reference;
            // svaExpressionSafe strips leading dots and rejects paths with
            // operator-class characters. When unsafe, fall through to a
            // doc-only block so the report stays parseable.
            std::string src_expr;
            std::string dst_clk_expr;
            const auto* destFF = index.unique(c.dest_signal);
            const auto* sourceFF = index.find(c.source_signal).last;
            const auto& sourcePath = sourceFF ? svaSignalPath(*sourceFF) : c.source_signal;
            if (destFF && c.dest_domain && destFF->domain == c.dest_domain && !destFF->declared_path.empty() &&
                (!sourceFF || !sourceFF->declared_path.empty()) && svaExpressionSafe(sourcePath, src_expr) &&
                svaExpressionSafe(destFF->clock_path, dst_clk_expr)) {
                out << "property cdc_" << id_safe << "_src_toggle;\n";
                out << "    @(" << edgeName(c.dest_domain->edge) << " " << dst_clk_expr << ") !$stable(" << src_expr
                    << ");\n";
                out << "endproperty\n";
                out << "cdc_" << id_safe << "_cover_toggle: cover property (cdc_"
                    << id_safe << "_src_toggle);\n";
            } else {
                out << "// Source path or destination FF clock is unresolved for SVA;\n";
                out << "// cover property skipped. Triage via the JSON report.\n";
            }
        } else {
            const auto stageAssertion = svaSyncAssertion(index, c, id_safe);
            const auto fifoAssertion = svaFifoGrayAssertion(index, c, id_safe);
            const auto fifoTransferAssertion = svaFifoTransferAssertion(index, c, id_safe);
            const auto reqAckAssertion = svaReqAckAssertion(index, c, id_safe);
            const auto dataHoldAssertion = svaReqAckDataAssertion(c, id_safe);
            if (stageAssertion) {
                const size_t asserted = stageAssertion->stage_pairs.size() + 1;
                if (asserted < stageAssertion->chain_stages)
                    out << "// Checks stages 1-" << asserted << " of this " << stageAssertion->chain_stages
                        << "-stage chain: stage " << asserted + 1
                        << " cannot be stated as a plain transfer (an enable, logic on the data, a condition "
                           "svlens cannot state, a width change, fan-out or an unnamed path).\n";
                out << "property p_" << stageAssertion->label << ";\n";
                out << "    @(" << edgeName(c.dest_domain->edge) << " " << stageAssertion->clock << ")";
                if (!stageAssertion->disable_condition.empty())
                    out << " disable iff (" << stageAssertion->disable_condition << ")";
                out << "\n        " << (stageAssertion->antecedent.empty() ? "1'b1" : stageAssertion->antecedent)
                    << " |=> (";
                for (size_t stage = 0; stage < stageAssertion->stage_pairs.size(); ++stage) {
                    if (stage)
                        out << " && ";
                    const auto& [prior, current] = stageAssertion->stage_pairs[stage];
                    out << current << " == $past(" << prior << ")";
                }
                out << ");\nendproperty\n";
                out << stageAssertion->label << ": assert property (p_" << stageAssertion->label << ");\n";
            }
            if (fifoAssertion) {
                out << "// Mirrors prim_fifo_async GrayWptr_A / GrayRptr_A; not a CDC safety proof.\n";
                out << "property p_" << fifoAssertion->label << ";\n";
                out << "    @(posedge " << fifoAssertion->clock << ") disable iff ((!" << fifoAssertion->reset
                    << ") !== '0)\n";
                out << "        $countones(" << fifoAssertion->signal << " ^ $past(" << fifoAssertion->signal
                    << ")) <= 1;\nendproperty\n";
                out << fifoAssertion->label << ": assert property (p_" << fifoAssertion->label << ");\n";
            }
            if (fifoTransferAssertion) {
                out << "// Checks pointer hold without an accepted FIFO transfer; not a CDC safety proof.\n";
                out << "property p_" << fifoTransferAssertion->label << ";\n";
                out << "    @(posedge " << fifoTransferAssertion->clock << ") disable iff ((!"
                    << fifoTransferAssertion->reset << ") !== '0)\n";
                out << "        !(" << fifoTransferAssertion->valid << " && " << fifoTransferAssertion->ready
                    << ") |=> $stable(" << fifoTransferAssertion->pointer << ");\nendproperty\n";
                out << fifoTransferAssertion->label << ": assert property (p_" << fifoTransferAssertion->label
                    << ");\n";
            }
            if (reqAckAssertion) {
                out << "// Mirrors prim_sync_reqack SyncReqAckAckNeedsReq; not a liveness or CDC safety proof.\n";
                out << "property p_" << reqAckAssertion->label << ";\n";
                out << "    @(posedge " << reqAckAssertion->clock << ") disable iff ((!" << reqAckAssertion->reset
                    << ") !== '0)\n";
                out << "        " << reqAckAssertion->acknowledgment << " |-> " << reqAckAssertion->request
                    << ";\nendproperty\n";
                out << reqAckAssertion->label << ": assert property (p_" << reqAckAssertion->label << ");\n";
            }
            if (dataHoldAssertion) {
                out << "// Mirrors prim_sync_reqack_data's caller data-hold contract; not a CDC safety proof.\n";
                out << "property p_" << dataHoldAssertion->label << ";\n";
                out << "    @(posedge " << dataHoldAssertion->clock << ") disable iff ((!" << dataHoldAssertion->reset
                    << ") !== '0)\n";
                if (dataHoldAssertion->src_to_dst) {
                    out << "        !$stable(" << dataHoldAssertion->data << ") |-> (!" << dataHoldAssertion->request
                        << " || (" << dataHoldAssertion->request << " && " << dataHoldAssertion->acknowledgment
                        << "));\n";
                } else {
                    out << "        " << dataHoldAssertion->request << " && " << dataHoldAssertion->acknowledgment
                        << " |-> ($past(" << dataHoldAssertion->data << ", 2) == " << dataHoldAssertion->data
                        << " && $stable(" << dataHoldAssertion->data << ")[*2]);\n";
                }
                out << "endproperty\n";
                out << dataHoldAssertion->label << ": assert property (p_" << dataHoldAssertion->label << ");\n";
            }
            if (!stageAssertion && !fifoAssertion && !fifoTransferAssertion && !reqAckAssertion && !dataHoldAssertion) {
                if (c.sync_type != SyncType::None) {
                    if (c.declaration)
                        out << "// Recognized " << sync_type
                            << " pattern, accepted on the declaration above; not verified for this record.\n";
                    else if (c.category == ViolationCategory::Info)
                        out << "// Verified " << sync_type
                            << " synchronizer; no safe generic assertion for this record.\n";
                    else
                        out << "// Review " << sync_type
                            << " pattern; synchronization is not verified for this record.\n";
                } else if (c.category == ViolationCategory::Info) {
                    out << "// INFO: no assertion for this record.\n";
                } else {
                    out << "// CAUTION/CONVENTION class — review manually.\n";
                }
            }
        }
        out << "\n";
    }
    out << "endmodule\n";
    return true;
}

bool ReportGenerator::generateDOT(const std::filesystem::path& output_path) const {
    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    out << "// Edge styles: red bold \"CDC\" = unsynchronized crossing (VIOLATION, or a cross-domain\n";
    out << "// edge with no crossing record); orange dashed = CAUTION/CONVENTION (review);\n";
    out << "// green = INFO, a recognized synchronizer or no path after all; gray dotted = waived.\n";
    out << "digraph CDC {\n";
    out << "  rankdir=LR;\n";
    out << "  node [shape=box, style=filled];\n\n";

    // Assign colors to domains
    static const char* palette[] = {
        "\"#A3CEF1\"", "\"#E8D5B7\"", "\"#B5EAD7\"", "\"#FFD6E0\"",
        "\"#C3B1E1\"", "\"#FFEAA7\"", "\"#DFE6E9\"", "\"#FAB1A0\""
    };
    constexpr int palette_size = 8;

    std::unordered_map<std::string, int> domain_color_idx;
    int color_counter = 0;
    for (auto& d : result_.clock_db.domains) {
        domain_color_idx[d->canonical_name] = color_counter % palette_size;
        color_counter++;
    }

    // Sanitize node name for DOT (replace dots with underscores)
    auto sanitize = [](const std::string& s) -> std::string {
        std::string out;
        for (char c : s) {
            out += (c == '.' || c == '[' || c == ']') ? '_' : c;
        }
        return out;
    };

    // Escape strings for DOT label="..." values
    auto dotEscape = [](const std::string& s) -> std::string {
        std::string out;
        for (char c : s) {
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else out += c;
        }
        return out;
    };

    // Emit FF nodes
    for (auto& ff : result_.ff_nodes) {
        std::string node_id = sanitize(ff->hier_path);
        std::string color = "\"#DFE6E9\""; // default grey
        if (ff->domain) {
            auto it = domain_color_idx.find(ff->domain->canonical_name);
            if (it != domain_color_idx.end()) {
                color = palette[it->second];
            }
        }
        out << "  " << node_id << " [label=\"" << dotEscape(ff->hier_path) << "\"";
        out << ", fillcolor=" << color;
        if (ff->domain)
            out << ", tooltip=\"domain: " << dotEscape(ff->domain->canonical_name) << "\"";
        out << "];\n";
    }

    out << "\n";

    // Crossing records keyed by "source\ndest" decide the edge style.
    std::unordered_map<std::string, const CrossingReport*> crossingByEdge;
    for (const auto& crossing : result_.crossings) {
        const auto key = crossing.source_signal + "\n" + crossing.dest_signal;
        auto [it, inserted] = crossingByEdge.emplace(key, &crossing);
        // Keep the most severe record when several share an edge.
        if (!inserted && crossing.category == ViolationCategory::Violation)
            it->second = &crossing;
    }

    // Emit edges
    for (auto& edge : result_.edges) {
        if (!edge.source || !edge.dest) continue;
        std::string src_id = sanitize(edge.source->hier_path);
        std::string dst_id = sanitize(edge.dest->hier_path);

        bool is_crossing = false;
        if (edge.source->domain && edge.dest->domain) {
            is_crossing = !edge.source->domain->isSameDomain(*edge.dest->domain);
        }
        const auto record = crossingByEdge.find(edge.source->hier_path + "\n" + edge.dest->hier_path);
        const CrossingReport* crossing = record == crossingByEdge.end() ? nullptr : record->second;

        out << "  " << src_id << " -> " << dst_id;
        if (crossing) {
            switch (crossing->category) {
            case ViolationCategory::Violation:
                out << " [color=red, penwidth=2.0, label=\"" << dotEscape("CDC") << "\"]";
                break;
            case ViolationCategory::Caution:
            case ViolationCategory::Convention:
                out << " [color=orange, style=dashed, label=\"" << dotEscape(crossing->id) << "\"]";
                break;
            case ViolationCategory::Info:
                out << " [color=darkgreen, label=\""
                    << dotEscape(crossing->declaration ? "declared: " + crossing->declaration->kind
                                 : crossing->sync_type == SyncType::None
                                     ? std::string(crossing->hold_check ? "no path" : "synchronized")
                                     : std::string("sync: ") + syncTypeToString(crossing->sync_type))
                    << "\"]";
                break;
            case ViolationCategory::Waived:
                out << " [color=gray50, style=dotted, label=\"" << dotEscape("waived") << "\"]";
                break;
            }
        } else if (is_crossing) {
            // No classification means no evidence of synchronization.
            out << " [color=red, penwidth=2.0, label=\"" << dotEscape("CDC") << "\"]";
        }
        out << ";\n";
    }

    out << "}\n";
    return finishWrite(out);
}

bool ReportGenerator::generateWaiverTemplate(const std::filesystem::path& output_path, bool includeCautions) const {
    // Suggested waivers, folded by source signal (the source_groups triage
    // order): a source with two or more open findings gets one grouped
    // suggestion, "src -> *", instead of one entry per downstream row, so
    // the reviewer decides once per source. A source with a single open
    // finding keeps the exact crossing -- grouping buys nothing there and
    // would only widen the waiver. Nothing here is applied: every entry
    // still needs a reviewed 'reason' (an empty one is rejected by
    // --waiver), and the comments state what each suggestion would also
    // waive beyond the open findings it was suggested for.
    struct Suggestion {
        std::string source;
        const CrossingReport* single = nullptr; // the only open finding, when open() == 1
        bool subtree = false;                   // source is "prefix.*" over sourceCount sources
        size_t sourceCount = 1;
        size_t openViolations = 0;
        size_t openCautions = 0;
        // Crossings from this source that are not open findings; a grouped
        // "src -> *" entry waives these too, so they are counted up front.
        size_t otherCautions = 0;
        size_t otherConventions = 0;
        size_t otherInfo = 0;
        size_t otherWaived = 0;
        std::set<std::string> rules;
        std::set<std::string> destDomains;
        std::set<std::string> destSignals;
        [[nodiscard]] size_t open() const { return openViolations + openCautions; }
        [[nodiscard]] size_t other() const { return otherCautions + otherConventions + otherInfo + otherWaived; }
    };
    std::vector<Suggestion> suggestions;
    std::unordered_map<std::string_view, size_t> bySource;
    bySource.reserve(result_.crossings.size());
    size_t openTotal = 0;
    for (const auto& c : result_.crossings) {
        auto [it, inserted] = bySource.try_emplace(c.source_signal, suggestions.size());
        if (inserted)
            suggestions.push_back(Suggestion{c.source_signal});
        auto& g = suggestions[it->second];
        const bool open =
            c.category == ViolationCategory::Violation || (includeCautions && c.category == ViolationCategory::Caution);
        if (!open) {
            switch (c.category) {
            case ViolationCategory::Caution:
                ++g.otherCautions;
                break;
            case ViolationCategory::Convention:
                ++g.otherConventions;
                break;
            case ViolationCategory::Info:
                ++g.otherInfo;
                break;
            case ViolationCategory::Waived:
                ++g.otherWaived;
                break;
            case ViolationCategory::Violation:
                break; // unreachable: violations are open
            }
            continue;
        }
        ++openTotal;
        if (c.category == ViolationCategory::Violation)
            ++g.openViolations;
        else
            ++g.openCautions;
        g.single = &c;
        if (!c.rule.empty())
            g.rules.insert(c.rule);
        g.destDomains.insert(c.dest_domain ? c.dest_domain->canonical_name : "(no dest domain)");
        g.destSignals.insert(c.dest_signal);
    }
    std::erase_if(suggestions, [](const Suggestion& g) { return g.open() == 0; });
    // Subtree suggestions: a register bank (spi_host u_reg, usbdev u_reg)
    // explodes as dozens of sibling sources with the same shape, and one
    // reviewed decision about the bank should not need one entry per
    // register. A prefix qualifies only when it is tight enough that the
    // suggestion is a review unit, not a blanket waiver:
    //   - at least three path components (top plus two instance levels),
    //     so a whole top-level IP instance is never suggested;
    //   - at least 3 distinct open sources and 20 open findings, so the
    //     fold actually saves entries;
    //   - non-open crossings from the subtree at most half the open
    //     count, so the entry does not mostly waive reviewed-clean rows.
    // Selection is greedy by entries saved; a source already covered by a
    // selected subtree is not folded again. The entry is source-side
    // only ("prefix.* -> *"), never pattern:, so crossings into the
    // subtree from outside are not waived.
    {
        struct Candidate {
            Suggestion agg;
            std::set<std::string> openSources;
        };
        std::map<std::string, Candidate> candidates;
        for (const auto& c : result_.crossings) {
            const bool open = c.category == ViolationCategory::Violation ||
                              (includeCautions && c.category == ViolationCategory::Caution);
            size_t components = 1;
            for (size_t pos = c.source_signal.find('.'); pos != std::string::npos;
                 pos = c.source_signal.find('.', pos + 1)) {
                ++components;
                // The prefix before this dot has components-1 segments;
                // require at least three (top plus two instance levels).
                if (components < 4 || pos + 1 >= c.source_signal.size())
                    continue;
                const std::string prefix = c.source_signal.substr(0, pos);
                if (prefix.find_first_of("*?") != std::string::npos)
                    continue;
                auto& cand = candidates[prefix];
                if (cand.agg.source.empty())
                    cand.agg.source = prefix + ".*";
                if (!open) {
                    switch (c.category) {
                    case ViolationCategory::Caution:
                        ++cand.agg.otherCautions;
                        break;
                    case ViolationCategory::Convention:
                        ++cand.agg.otherConventions;
                        break;
                    case ViolationCategory::Info:
                        ++cand.agg.otherInfo;
                        break;
                    case ViolationCategory::Waived:
                        ++cand.agg.otherWaived;
                        break;
                    case ViolationCategory::Violation:
                        break; // unreachable
                    }
                    continue;
                }
                cand.openSources.insert(c.source_signal);
                if (c.category == ViolationCategory::Violation)
                    ++cand.agg.openViolations;
                else
                    ++cand.agg.openCautions;
                if (!c.rule.empty())
                    cand.agg.rules.insert(c.rule);
                cand.agg.destDomains.insert(c.dest_domain ? c.dest_domain->canonical_name : "(no dest domain)");
                cand.agg.destSignals.insert(c.dest_signal);
            }
        }
        std::vector<Candidate*> qualifying;
        for (auto& [prefix, cand] : candidates) {
            if (cand.openSources.size() >= 3 && cand.agg.open() >= 20 && cand.agg.other() * 2 <= cand.agg.open())
                qualifying.push_back(&cand);
        }
        std::sort(qualifying.begin(), qualifying.end(), [](const Candidate* a, const Candidate* b) {
            return std::make_tuple(b->openSources.size(), b->agg.open(), a->agg.source) <
                   std::make_tuple(a->openSources.size(), a->agg.open(), b->agg.source);
        });
        std::set<std::string> coveredSources;
        std::vector<Suggestion> subtreeSuggestions;
        for (auto* cand : qualifying) {
            if (std::ranges::any_of(cand->openSources,
                                    [&](const std::string& s) { return coveredSources.contains(s); }))
                continue;
            coveredSources.insert(cand->openSources.begin(), cand->openSources.end());
            cand->agg.subtree = true;
            cand->agg.sourceCount = cand->openSources.size();
            subtreeSuggestions.push_back(std::move(cand->agg));
        }
        if (!subtreeSuggestions.empty()) {
            std::erase_if(suggestions, [&](const Suggestion& g) { return coveredSources.contains(g.source); });
            suggestions.insert(suggestions.end(), std::make_move_iterator(subtreeSuggestions.begin()),
                               std::make_move_iterator(subtreeSuggestions.end()));
        }
    }
    // Largest source first: the head of the file is where one reviewed
    // decision removes the most rows. Name breaks ties deterministically.
    std::sort(suggestions.begin(), suggestions.end(), [](const Suggestion& a, const Suggestion& b) {
        return std::make_tuple(b.open(), b.openViolations, a.source) <
               std::make_tuple(a.open(), a.openViolations, b.source);
    });
    const size_t grouped = static_cast<size_t>(
        std::count_if(suggestions.begin(), suggestions.end(), [](const Suggestion& g) { return g.open() >= 2; }));
    const size_t groupedOpen = [&] {
        size_t n = 0;
        for (const auto& g : suggestions)
            if (g.open() >= 2)
                n += g.open();
        return n;
    }();

    auto yamlQuoted = [](const std::string& text) {
        std::string quoted = "\"";
        for (const char ch : text) {
            if (ch == '"' || ch == '\\')
                quoted += '\\';
            quoted += ch;
        }
        return quoted + "\"";
    };
    auto joinCapped = [](const std::set<std::string>& values) {
        std::string joined;
        size_t shown = 0;
        for (const auto& value : values) {
            if (shown == 6) {
                joined += ", +" + std::to_string(values.size() - shown) + " more";
                break;
            }
            joined += (shown++ == 0 ? "" : ", ") + value;
        }
        return joined;
    };

    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    out << "# svlens cdc waiver suggestions: open findings folded by source signal,\n";
    const size_t subtreeCount = static_cast<size_t>(
        std::count_if(suggestions.begin(), suggestions.end(), [](const Suggestion& g) { return g.subtree; }));
    out << "# largest source first. " << openTotal << " open finding(s) in " << suggestions.size() << " entr"
        << (suggestions.size() == 1 ? "y" : "ies") << ": " << grouped << " grouped suggestion(s) covering "
        << groupedOpen << " finding(s), " << (suggestions.size() - grouped) << " single exact crossing(s)";
    if (subtreeCount > 0)
        out << "; " << subtreeCount << " of the grouped suggestion(s) fold a whole subtree (\"prefix.* -> *\")";
    out << ".\n";
    out << "# Suggestions only -- nothing is waived by this file. Review each source,\n";
    out << "# fill in 'reason' (required; entries with an empty reason are rejected),\n";
    out << "# delete entries you do not intend to waive, then pass the file with --waiver.\n";
    out << "# A grouped \"src -> *\" entry waives every crossing from that source --\n";
    out << "# including the non-open crossings counted in its comment and any future\n";
    out << "# crossing from the same source -- so narrow it (exact dest, or a dest\n";
    out << "# glob) when only some destinations are reviewed. A subtree entry\n";
    out << "# (\"prefix.* -> *\") folds sibling sources under one prefix; it is\n";
    out << "# source-side only, so crossings into the subtree are not waived.\n";
    out << "waivers:\n";
    int waiver_num = 0;
    size_t covered = 0;
    for (const auto& g : suggestions) {
        waiver_num++;
        covered += g.open();
        char id_buf[24];
        snprintf(id_buf, sizeof(id_buf), "WAIVE-%03d", waiver_num);
        const bool isGrouped = g.open() >= 2;
        if (isGrouped) {
            out << "  # SUGGESTED " << (g.subtree ? "SUBTREE" : "GROUP") << ": " << g.open()
                << " open finding(s) from ";
            if (g.subtree)
                out << g.sourceCount << " source(s) under this subtree";
            else
                out << "this source";
            out << " (" << g.openViolations << " VIOLATION, " << g.openCautions
                << " CAUTION); rules: " << (g.rules.empty() ? "(none)" : joinCapped(g.rules))
                << "; dest domain(s): " << g.destDomains.size() << " (" << joinCapped(g.destDomains)
                << "); distinct dest(s): " << g.destSignals.size() << "\n";
            char percent[16];
            snprintf(percent, sizeof(percent), "%.1f",
                     openTotal == 0 ? 0.0 : 100.0 * static_cast<double>(covered) / static_cast<double>(openTotal));
            out << "  #   Entries up to here cover " << covered << "/" << openTotal << " open finding(s) (" << percent
                << "%).\n";
            if (g.other() > 0) {
                out << "  #   Also waives " << g.other() << " non-open crossing(s) from this "
                    << (g.subtree ? "subtree" : "source") << ":";
                const std::pair<size_t, const char*> parts[] = {{g.otherCautions, "CAUTION"},
                                                                {g.otherConventions, "CONVENTION"},
                                                                {g.otherInfo, "INFO"},
                                                                {g.otherWaived, "already WAIVED"}};
                bool first = true;
                for (const auto& [count, label] : parts) {
                    if (count == 0)
                        continue;
                    out << (first ? " " : ", ") << count << " " << label;
                    first = false;
                }
                out << ".\n";
            }
            if (g.rules.size() > 1 || g.destDomains.size() > 1)
                out << "  #   WARNING: mixed rules and/or dest domains -- one waiver here can hide distinct\n"
                       "  #   real problems among the noise; review per rule/domain or narrow the crossing.\n";
            if (g.subtree)
                out << "  #   WARNING: subtree entry -- waives every crossing from any source under this\n"
                       "  #   prefix, including future sources added there; review the whole subtree as\n"
                       "  #   one unit or narrow it to the sources actually reviewed.\n";
        }
        if (!g.subtree && g.source.find_first_of("*?") != std::string::npos)
            out << "  #   WARNING: the source name contains glob characters (* or ?), so this entry\n"
                   "  #   matches more than this one source; check what it captures before use.\n";
        out << "  - id: " << id_buf;
        if (!isGrouped && g.single)
            out << "  # " << g.single->id << (g.single->rule.empty() ? "" : " " + g.single->rule);
        out << "\n";
        out << "    crossing: "
            << yamlQuoted(isGrouped ? g.source + " -> *" : g.source + " -> " + g.single->dest_signal) << "\n";
        out << "    reason: \"\"\n";
        out << "    owner: \"\"\n";
        out << "    date: \"\"\n";
    }
    if (waiver_num == 0)
        out << "  []\n";
    return finishWrite(out);
}

} // namespace sv_cdccheck
