#include "sv-cdccheck/sync_verifier.h"
#include "bit_model.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include "sv-cdccheck/sdc_parser.h"

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <cstdint>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>

namespace sv_cdccheck {

namespace {

using AliasPredecessors = std::unordered_map<std::string, std::vector<std::pair<std::string, bool>>>;

void explainSelector(CrossingReport& row, const FFNode& gate, const FFNode& dest) {
    const auto& a = *gate.domain;
    const auto& b = *dest.domain;
    const auto* from = a.source;
    const auto* to = b.source;
    std::string reason = "domain";
    const char* detail = "Its clock domain differs from the receiver's.";
    if (from && to && (from == to || (!from->sgdc_domain.empty() && from->sgdc_domain == to->sgdc_domain))) {
        if (a.edge != b.edge) {
            reason = "edge";
            detail = "The registers use opposite edges.";
        } else if (from->period_ns != to->period_ns) {
            reason = "period";
            detail = "The declared periods do not match.";
        } else if (from->sgdc_edges != to->sgdc_edges) {
            reason = "waveform";
            detail = "The declared clock waveforms do not match.";
        }
    }
    auto sel = std::make_shared<CrossingReport::CaptureSelector>(
        gate.hier_path, from ? from->name : a.canonical_name, to ? to->name : b.canonical_name, reason, a.edge, b.edge);
    row.rationale += " Selector " + sel->signal + " (" + edgeName(sel->edge) + " " + sel->clock + ") controls " +
                     dest.hier_path + " (" + edgeName(sel->receiver_edge) + " " + sel->receiver_clock + "). " + detail +
                     " A downstream copy cannot synchronize this selector.";
    row.capture_selector = std::move(sel);
}

struct ResolvedFFDriver {
    const FFNode* ff;
    bool inverted;
};

void addPredecessors(AliasPredecessors& target, const auto& aliases, bool inverted = false) {
    for (const auto& [source, destinations] : aliases)
        for (const auto& dest : destinations)
            target[dest].emplace_back(source, inverted);
}

// A mux, multi-driver or cycle cannot establish a unique pin origin.
std::optional<SignalLevel> uniqueAliasRoot(SignalLevel pin, const AliasPredecessors& predecessors,
                                           const ClockDatabase* clocks,
                                           const std::unordered_set<std::string>& ambiguous) {
    std::unordered_set<std::string> seen;
    while (seen.insert(pin.path).second) {
        // A second driver (e.g. a gate) may have no alias edge.
        if (ambiguous.contains(pin.path) || (clocks && clocks->ambiguous_reset_routes.contains(pin.path)))
            return std::nullopt;
        const auto it = predecessors.find(pin.path);
        if (it == predecessors.end())
            return pin;
        if (it->second.size() != 1)
            return std::nullopt;
        const auto& [parent, inverted] = it->second.front();
        pin = {parent, pin.high != inverted};
    }
    return std::nullopt;
}

std::optional<ResolvedFFDriver>
findUniqueFFDriver(const std::string& path, const std::unordered_map<std::string, const FFNode*>& ff_by_path,
                   const AliasPredecessors& predecessors, const std::unordered_set<std::string>& ambiguous_ff_paths,
                   const std::unordered_map<std::string, ResetMuxInputs>* reset_muxes = nullptr,
                   const AliasPredecessors* indexed_field_predecessors = nullptr,
                   std::unordered_set<std::string>* active_muxes = nullptr) {
    std::unordered_set<std::string> localActiveMuxes;
    if (!active_muxes)
        active_muxes = &localActiveMuxes;
    const FFNode* driver = nullptr;
    std::optional<bool> driverInverted;
    std::array<std::unordered_set<std::string>, 2> visited;
    std::vector<std::pair<std::string, bool>> pending{{path, false}};
    while (!pending.empty()) {
        auto [current, inverted] = std::move(pending.back());
        pending.pop_back();
        if (!visited[static_cast<size_t>(inverted)].insert(current).second)
            continue;
        if (reset_muxes) {
            if (auto aliases = predecessors.find(current); aliases != predecessors.end()) {
                std::unordered_set<std::string> sources;
                bool hasMuxSource = false;
                for (const auto& [source, _] : aliases->second) {
                    sources.insert(source);
                    hasMuxSource |= reset_muxes->contains(source);
                }
                if (hasMuxSource && sources.size() > 1)
                    return std::nullopt;
            }
        }
        if (reset_muxes) {
            if (auto mux = reset_muxes->find(current); mux != reset_muxes->end()) {
                if (!mux->second.selected_input)
                    return std::nullopt;
                if (!active_muxes->insert(current).second)
                    return std::nullopt;
                const auto branch = findUniqueFFDriver(
                    *mux->second.selected_input ? mux->second.input1 : mux->second.input0, ff_by_path, predecessors,
                    ambiguous_ff_paths, reset_muxes, indexed_field_predecessors, active_muxes);
                active_muxes->erase(current);
                if (!branch)
                    return std::nullopt;
                const bool branchInverted = inverted != branch->inverted;
                if (driver && (driver != branch->ff || driverInverted != branchInverted))
                    return std::nullopt;
                driver = branch->ff;
                driverInverted = branchInverted;
            }
        }
        if (ambiguous_ff_paths.contains(current))
            return std::nullopt;
        if (auto ff = ff_by_path.find(current); ff != ff_by_path.end()) {
            if (driver && (driver != ff->second || driverInverted != inverted))
                return std::nullopt;
            driver = ff->second;
            driverInverted = inverted;
        }
        if (auto aliases = predecessors.find(current); aliases != predecessors.end()) {
            for (const auto& [source, edgeInverted] : aliases->second)
                pending.emplace_back(source, inverted != edgeInverted);
        }
        if (indexed_field_predecessors && current.ends_with(']')) {
            const auto bracket = current.rfind('[');
            if (bracket != std::string::npos) {
                const auto base = current.substr(0, bracket);
                if (auto fields = indexed_field_predecessors->find(base); fields != indexed_field_predecessors->end()) {
                    const auto suffix = current.substr(bracket);
                    for (const auto& [source, edgeInverted] : fields->second)
                        pending.emplace_back(source + suffix, inverted != edgeInverted);
                }
            }
        }
    }
    if (!driver)
        return std::nullopt;
    return ResolvedFFDriver{driver, *driverInverted};
}

} // namespace

SyncVerifier::SyncVerifier(std::vector<CrossingReport>& crossings,
                           const std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                           const std::vector<FFEdge>& edges,
                           const ClockDatabase* clock_db)
    : crossings_(crossings), ff_nodes_(ff_nodes), edges_(edges), clock_db_(clock_db) {}

bool SyncVerifier::isSingleSourceFF(const FFNode* ff) {
    if (!ff) return false;
    const auto& fanin = ff->fanin_signals;
    // The semantics is "exactly one runtime input known to be
    // tracked." `fanin.size() == 1` is meaningful ONLY when the
    // body was actually walked (`fanin_populated == true`),
    // otherwise a library-cell stub that happens to have one
    // recorded port connection would falsely qualify. The
    // empty-fanin case is the inverse: it's acceptable only when
    // the body was NOT walked (stub), since a walked-but-empty
    // body means no runtime input. (Code-reviewer Round 12 #3.)
    // A shift register is an input of itself.
    return (fanin.size() == 1 + (ff->self_shift ? ff->own_inputs : 0) && ff->fanin_populated) ||
           (fanin.empty() && !ff->fanin_populated);
}

// Older graph producers and opaque cells have no bit evidence. A known
// disjoint lane, however, cannot be another stage of this crossing.
static bool usesCapturedBit(const FFEdge* incoming, const BitRoute& use) {
    return !incoming || incoming->bit_routes.empty() ||
           std::ranges::any_of(incoming->bit_routes, [&](const BitRoute& input) {
               return !input.control && input.dst_lo < use.src_hi && use.src_lo < input.dst_hi;
           });
}

bool SyncVerifier::sameCaptureDomain(const ClockDomain* a, const ClockDomain* b) const {
    return a == b || (a && b && clock_db_ && clock_db_->sameCaptureDomain(*a, *b));
}

bool SyncVerifier::isSyncCopy(const FFEdge& edge, const ClockDomain* launch) const {
    // A third SGDC clock can match both endpoints of an asynchronous pair.
    // Returning to the launch domain cannot add a receiving stage.
    // The first sample cannot gate its own transfer. A settled request,
    // however, can gate a later acknowledgement copy.
    return edge.dest && sameCaptureDomain(edge.dest->domain, edge.source->domain) &&
           (!launch || (!sameCaptureDomain(launch, edge.dest->domain) &&
                        std::ranges::none_of(edge.bit_routes, &BitRoute::control))) &&
           !edge.control_only && !edge.has_comb_logic && !edge.dest->overlaps &&
           // The proof of a shift register shows what each of its bits takes.
           (edge.dest->proven_shift ||
            (!edge.indexed_write &&
             (isSingleSourceFF(edge.dest) || (edge.dest->fanin_signals.size() > 1 && !isMixture(*edge.dest)))));
}

static int sourceAt(const BitRoute& route, int dest) {
    return route.src_lo + (route.broadcast ? 0 : dest - route.dst_lo);
}

// The routes of a loop or an array copy give every lane the whole range.
static bool isExact(const BitRoute& route) {
    return !route.control && (route.positional || route.broadcast);
}

static bool overlap(const BitRoute& a, const BitRoute& b) {
    return a.dst_lo < b.dst_hi && b.dst_lo < a.dst_hi;
}

// Whether two exact routes from one flop bring different bits of it to the same place.
static bool takeDifferentBits(const BitRoute& a, const BitRoute& b) {
    // Compare the actual source at the common positions. An aligned
    // slice advances, while every bit of a broadcast reads one source.
    const int lo = std::max(a.dst_lo, b.dst_lo);
    return overlap(a, b) && (sourceAt(a, lo) != sourceAt(b, lo) ||
                             (a.broadcast != b.broadcast && std::min(a.dst_hi, b.dst_hi) - lo > 1));
}

// As in `if (r) s <= v[0]; else s <= v[1];`.
bool SyncVerifier::mixesOwnBits(const FFEdge& input) {
    auto routes = input.bit_routes;
    std::erase_if(routes, [](const BitRoute& route) { return !isExact(route); });
    std::ranges::sort(routes, {}, &BitRoute::dst_lo);
    for (auto a = routes.begin(); a != routes.end(); ++a)
        for (auto b = a + 1; b != routes.end() && b->dst_lo < a->dst_hi; ++b)
            if (takeDifferentBits(*a, *b))
                return true;
    return false;
}

bool SyncVerifier::mixesOneName(const FFNode& ff) const {
    const auto it = data_to_.find(&ff);
    if (!isSingleSourceFF(&ff) || it == data_to_.end() || one_source_.contains(&ff))
        return false;
    return std::ranges::any_of(it->second, [&](const FFEdge* input) {
        // Behind logic the name can be that of a wire, which Ac_cdc02 reports.
        if (input->has_comb_logic || input->indexed_read)
            return false;
        if (it->second.size() == 1)
            return mixesOwnBits(*input);
        return std::ranges::any_of(input->bit_routes,
                                   [&](const BitRoute& bits) { return sharesDestBits(ff, *input->source, bits); });
    });
}

bool SyncVerifier::isMixture(const FFNode& ff) const {
    const auto [known, added] = mixtures_.try_emplace(&ff, ff.fanin_signals.size() > 1);
    if (added && !known->second)
        known->second = mixesOneName(ff);
    // In `s0 <= {a, b}` each input has bits of its own, as if a wire held the word.
    if (const auto it = data_to_.find(&ff); added && ff.fanin_signals.size() > 1 && it != data_to_.end())
        known->second = std::ranges::any_of(it->second, [&](const FFEdge* input) {
            // The enable in `s <= en ? d : s;`.
            if (held_.contains(&ff) && sameCaptureDomain(input->source->domain, ff.domain) &&
                !input->bit_routes.empty() && std::ranges::all_of(input->bit_routes, &BitRoute::control))
                return false;
            return input->has_comb_logic || input->bit_mapping_missing || sharesDestBits(*input) ||
                   std::ranges::any_of(input->bit_routes, [](const BitRoute& bits) {
                       return bits.control || (!bits.positional && !bits.broadcast);
                   });
        });
    return known->second;
}

// A competing input is structural evidence. A copy requires the verified
// next-state equation from directStageBit, even when the offsets match.
static void explainStageRead(CrossingReport& row, const FFEdge& edge, int bit, const BitRoute* copy) {
    if (row.stage_read || edge.bit_mapping_partial || edge.indexed_read || edge.indexed_write ||
        edge.bit_routes.size() < 2 || edge.control_only)
        return;
    CrossingReport::StageRead read{edge.dest->hier_path, bit, copy ? copy->dst_lo : -1};
    for (const auto& r : edge.bit_routes) {
        if (r.control || (!r.positional && !r.broadcast))
            return;
        if (bit < r.src_lo || bit >= r.src_hi)
            continue;
        int target = r.dst_lo + (r.broadcast ? 0 : bit - r.src_lo);
        if (!copy) {
            if (r.positional)
                read.reader_offset = target;
            continue;
        }
        if (target == read.reader_offset && r.broadcast)
            ++target;
        if (target != read.reader_offset && target < r.dst_hi &&
            (!read.other_reader_offset || target < *read.other_reader_offset))
            read.other_reader_offset = target;
    }
    const auto first = edge.source->hier_path + " offset " + std::to_string(bit);
    const auto dest = read.reader + " offset " + std::to_string(read.reader_offset);
    if (copy) {
        row.rationale += " " + dest + " copies " + first + ".";
        if (read.other_reader_offset)
            row.rationale += " This first-stage bit also feeds " + read.reader + " offset " +
                             std::to_string(*read.other_reader_offset) + ".";
    } else {
        if (read.reader_offset < 0)
            return;
        for (const auto& r : edge.bit_routes)
            if (r.dst_lo <= read.reader_offset && read.reader_offset < r.dst_hi) {
                const auto other = sourceAt(r, read.reader_offset);
                if (other != bit) {
                    read.other_first_offset = other;
                    break;
                }
            }
        if (!read.other_first_offset)
            return;
        row.rationale += " " + dest + " has routes from " + first + " and offset " +
                         std::to_string(*read.other_first_offset) + ". No unconditional second-stage copy was found.";
    }
    row.stage_read = std::make_shared<CrossingReport::StageRead>(std::move(read));
}

bool SyncVerifier::sharesDestBits(const FFEdge& edge) const {
    if (edge.dest->proven_shift)
        return false;
    if (edge.indexed_read)
        return true;
    return std::ranges::any_of(edge.bit_routes,
                               [&](const BitRoute& route) { return sharesDestBits(*edge.dest, *edge.source, route); });
}

bool SyncVerifier::sharesDestBits(const FFNode& dest, const FFNode& source, const BitRoute& route) const {
    if (!isExact(route))
        return false;
    auto overlaps = [&](int lo, int hi) { return route.dst_lo < hi && lo < route.dst_hi; };
    auto other = [&](const FFNode* from, const BitRoute& b) {
        return from == &source ? takeDifferentBits(route, b) : overlap(route, b);
    };
    if ((!held_.contains(&dest) &&
         std::ranges::any_of(dest.own_routes, [&](const BitRoute& b) { return other(&dest, b); })) ||
        std::ranges::any_of(dest.outside_data, [&](const auto& bits) { return overlaps(bits.first, bits.second); }))
        return true;
    const auto it = data_to_.find(&dest);
    return it != data_to_.end() && std::ranges::any_of(it->second, [&](const FFEdge* input) {
               return std::ranges::any_of(input->bit_routes,
                                          [&](const BitRoute& b) { return isExact(b) && other(input->source, b); });
           });
}

bool SyncVerifier::isNextStage(const FFEdge& edge, const FFEdge* incoming) const {
    if (!isSyncCopy(edge, incoming ? incoming->source->domain : nullptr) || sharesDestBits(edge))
        return directStageBit(edge, incoming).has_value();
    if (incoming && incoming->bit_mapping_partial && incoming->bit_mapping_missing && edge.source->width > 1) {
        if (edge.bit_mapping_partial || edge.indexed_read || edge.indexed_write)
            return false;
        const auto lane = directCaptureBit(*incoming);
        return lane && std::ranges::any_of(edge.bit_routes, [&](const BitRoute& use) {
                   return !use.control && use.positional && use.src_lo <= *lane && *lane < use.src_hi;
               });
    }
    return edge.source->self_shift || !incoming || edge.bit_routes.empty() ||
           std::ranges::any_of(edge.bit_routes,
                               [&](const BitRoute& use) { return !use.control && usesCapturedBit(incoming, use); });
}

const FFNode* SyncVerifier::findNextFF(const FFNode* ff, const FFEdge* incoming) const {
    auto it = edges_from_.find(ff);
    if (it == edges_from_.end())
        return nullptr;
    const auto next =
        std::ranges::find_if(it->second, [&](const FFEdge* edge) { return isNextStage(*edge, incoming); });
    return next == it->second.end() ? nullptr : (*next)->dest;
}

// A single scalar NOT preserves transitions, not the sampled level. Keep
// it out of isSyncCopy and the protocol checks that depend on equality.
const FFEdge* SyncVerifier::invertingStage(const FFEdge* incoming) const {
    if (!incoming || incoming->scalar_path != FFEdge::ScalarPath::Wire || incoming->has_comb_logic)
        return nullptr;
    const auto* first = incoming->dest;
    const auto out = edges_from_.find(first);
    if (out == edges_from_.end() || out->second.size() != 1 || outputs_.contains(first))
        return nullptr;
    const auto* next = out->second.front();
    const auto valid = [this](const FFEdge& edge) {
        return edge.dest && !edge.dest->drives_event_or_primitive && !edge.bit_mapping_missing && !edge.control_only &&
               !edge.indexed_write && !edge.reconvergent && edge.bit_routes.size() == 1 &&
               !edge.bit_routes.front().control && !ambiguous_ff_paths_.contains(edge.dest->hier_path);
    };
    if (next->scalar_path != FFEdge::ScalarPath::Inverter || !next->has_comb_logic || !valid(*incoming) ||
        !valid(*next) || ambiguous_ff_paths_.contains(incoming->source->hier_path) ||
        !sameCaptureDomain(first->domain, next->dest->domain) ||
        sameCaptureDomain(incoming->source->domain, next->dest->domain))
        return nullptr;
    return next;
}

int SyncVerifier::countSyncStages(const FFNode* first, const FFEdge* incoming, const FFEdge* inverter) const {
    if (!first)
        return 0;

    // Past the initial pair, a flop is one more stage
    // only while the chain stays a pure pass-through: the stage before it
    // drives no other flop, and it copies that stage unchanged on every
    // clock (FFNode::plain_capture: no enable, no logic; findNextFF already
    // requires the same clock and no logic between the flops) at the
    // stage's width. After a shift-register synchronizer the next stage
    // takes the one element it shifts out. A bit of the synchronized value
    // read by an observer flop, an enabled or computing register, or a
    // delay flop next to an edge detector is functional logic after the
    // synchronizer.
    auto extendsPlainChain = [this](const FFNode* stage, const FFNode* next) {
        const int stageWidth = stage->shift_stages > 0 ? stage->bitSpan() / stage->shift_stages : stage->width;
        // A single unconditional concatenation may restate the same word.
        // The classifier checks coverage. The routes below must also prove order.
        const bool slices = !next->slice_input.empty() && !next->partial_slices &&
                            next->slice_input == stage->hier_path && !stage->self_shift;
        if ((!next->plain_capture && !slices) || next->width != stageWidth || outputs_.contains(stage) ||
            !stage->other_reads.empty())
            return false;
        const auto it = edges_from_.find(stage);
        if (it == edges_from_.end())
            return false;
        for (const auto* edge : it->second) {
            if (!edge->dest || edge->dest == stage)
                continue;
            if (edge->dest != next || std::ranges::any_of(edge->bit_routes, &BitRoute::broadcast))
                return false;
            // Equal widths can hide a dropped or duplicated lane. Beyond the
            // second stage only an unchanged word extends the entire chain.
            if (stage->self_shift || stage->bitSpan() == 1)
                continue;
            if (edge->bit_mapping_missing)
                return false;
            // A counted loop has already been checked by the classifier.
            // The basic graph has no bit routes, and loops can lack positions.
            if (edge->bit_routes.empty() || !std::ranges::all_of(edge->bit_routes, &BitRoute::positional)) {
                if (slices)
                    return false;
                continue;
            }
            std::vector<std::pair<int, int>> lanes;
            for (const auto& bits : edge->bit_routes) {
                if (bits.control || bits.src_lo != bits.dst_lo)
                    return false;
                lanes.emplace_back(bits.src_lo, bits.src_hi);
            }
            std::ranges::sort(lanes);
            int end = 0;
            for (const auto& [lo, hi] : lanes) {
                if (lo > end)
                    return false;
                end = std::max(end, hi);
            }
            if (end != stage->bitSpan())
                return false;
        }
        return true;
    };
    // A self-shift register holds its stages itself when it is a
    // synchronizer (FFNode::shift_stages). Any other one (a deserializer read
    // in parallel or an enabled shift) keeps the two stages
    // historically credited to it and extends no further.
    if (first->self_shift && first->shift_stages == 0)
        return 2;
    const int own = first->self_shift ? first->shift_stages : 1;
    auto countFrom = [&](const FFNode* next) {
        int stages = own;
        std::unordered_set<const FFNode*> seen{first};
        const FFNode* stage = first;
        for (; next && seen.insert(next).second; next = findNextFF(stage)) {
            if (stages >= 2 && !extendsPlainChain(stage, next))
                break;
            // A shared SGDC domain cannot bridge a pair explicitly declared asynchronous.
            if (stage->domain != next->domain &&
                ((incoming && sameCaptureDomain(incoming->source->domain, next->domain)) ||
                 std::ranges::any_of(
                     seen, [&](const FFNode* prior) { return !sameCaptureDomain(prior->domain, next->domain); })))
                break;
            stages += std::max(next->shift_stages, 1);
            stage = next;
            if (next->self_shift && !next->shift_stages)
                break; // something reads its stages, so that no later flop is behind all of them
        }
        return stages;
    };
    if (inverter)
        return countFrom(inverter->dest);
    // Each bit of a wide first stage can have a chain of its own. The shortest one counts.
    std::optional<int> shortest;
    if (const auto out = edges_from_.find(first); out != edges_from_.end())
        for (const auto* edge : out->second)
            if (isNextStage(*edge, incoming)) {
                const int stages = countFrom(edge->dest);
                shortest = std::min(shortest.value_or(stages), stages);
            }
    return shortest.value_or(own);
}

void SyncVerifier::reviewSgdc(std::vector<CrossingReport>& boundaries) const {
    if (!clock_db_)
        return;
    // The constrained structural review treats multiple launch paths
    // before a synchronizer as a glitch hazard at its first capture.
    std::unordered_map<std::string, size_t> drivers;
    for (const auto& c : crossings_)
        if (c.rule == "Ac_cdc02")
            ++drivers[c.dest_signal];
    std::vector<CrossingReport> supplemental;
    std::unordered_set<std::string> reviewed;
    for (auto& c : crossings_) {
        if (c.rule == "Ac_cdc02" && c.category == ViolationCategory::Caution && drivers[c.dest_signal] > 1) {
            c.category = ViolationCategory::Violation;
            c.severity = Severity::High;
            c.id = "VIOLATION-";
            c.rationale += " Multiple paths feed the first capture through combinational logic.";
        }
        if (c.relationship == "asynchronous" && isFlopChainSync(c.sync_type) &&
            (c.rule == "Ac_cdc01" || c.rule == "Ac_cdc04")) {
            const auto* edge = findEdge(c.source_signal, c.dest_signal);
            if (edge && edge->dest->width > 1) {
                const auto missing = uncopiedLanes(*edge);
                if (!missing.empty()) {
                    auto& raw = supplemental.emplace_back(c);
                    raw.id = "VIOLATION-";
                    raw.rule = "Ac_cdc01";
                    raw.category = ViolationCategory::Violation;
                    raw.severity = Severity::High;
                    raw.sync_type = SyncType::None;
                    raw.sync_stages.reset();
                    raw.parallel_capture = false;
                    raw.rationale = "Packed offsets " + missing +
                                    " have no second capture. No downstream use of these offsets was found.";
                    raw.recommendation = "[Ac_cdc01] Check for unused first-stage bits. Remove unused lanes or "
                                         "synchronize them before use.";
                    c.rationale += " Chain evidence applies only to the copied slice.";
                }
            }
        }
        // A structural Gray proof cannot bound skew at the capture flops.
        // Preserve the original chain evidence and report the remaining
        // physical constraint once per bus, unless Ac_cdc04 already did.
        if (c.rule == "Ac_cdc04" || c.rule == "Ac_cdc03" || c.relationship != "asynchronous")
            continue;
        const auto* edge = findEdge(c.source_signal, c.dest_signal);
        if (!edge || edge->source->width < 2 || edge->dest->bitSpan() < 2 ||
            !std::ranges::any_of(
                edge->bit_routes,
                [](const BitRoute& route) {
                    return !route.control && route.src_hi - route.src_lo > 1 && route.dst_hi - route.dst_lo > 1;
                }))
            continue;
        if (const auto it = overlapping_enables_.find(edge); it != overlapping_enables_.end() &&
                                                             c.category == ViolationCategory::Violation &&
                                                             c.sync_type == SyncType::None)
            reviewEnableOverlap(c, *edge, *it->second);
        std::string evidence;
        if (!c.sync_stages || *c.sync_stages < 2) {
            evidence = partialCopyEvidence(*edge, c);
            if (evidence.empty())
                continue;
            c.rationale += evidence;
        } else if (!c.parallel_capture)
            continue;
        if (!reviewed.insert(c.dest_signal).second)
            continue;
        auto& bus = supplemental.emplace_back();
        bus.rule = "Bus_coherency";
        bus.id = "CAUTION-";
        bus.category = ViolationCategory::Caution;
        bus.severity = Severity::Medium;
        bus.source_signal = c.source_signal;
        bus.dest_signal = c.dest_signal;
        bus.source_domain = c.source_domain;
        bus.dest_domain = c.dest_domain;
        bus.relationship = c.relationship;
        bus.rationale = "Parallel synchronization does not establish bundle skew or coherent arrival." + evidence;
        bus.recommendation = "[Bus_coherency] Check inter-bit skew and source transition constraints.";
    }
    for (auto& row : supplemental)
        crossings_.push_back(std::move(row));
    reviewSgdcPorts(boundaries);
}

// A full-width launch can have a second stage for only a fixed slice.
// Keep its chain evidence separate from the remaining first-stage bits.
std::string SyncVerifier::uncopiedLanes(const FFEdge& edge) const {
    const auto* first = edge.dest;
    const int width = first->width;
    const auto it = edges_from_.find(first);
    if (width < 2 || edge.source->width != width || !first->nonblocking_copy || edge.has_comb_logic ||
        edge.bit_mapping_missing || edge.indexed_write || edge.bit_routes.size() != 1 ||
        edge.bit_routes.front() != BitRoute{0, width, 0, width, false, true} || outputs_.contains(first) ||
        first->drives_event_or_primitive || it == edges_from_.end() || it->second.size() != 1 ||
        ambiguous_ff_paths_.contains(first->hier_path))
        return {};
    const auto* next = it->second.front();
    if (!isSyncCopy(*next, edge.source->domain) || next->bit_mapping_missing || next->bit_routes.size() != 1 ||
        ambiguous_ff_paths_.contains(next->dest->hier_path))
        return {};
    const auto& bits = next->bit_routes.front();
    if (!bits.positional || bits.control || bits.dst_lo != 0 || bits.dst_hi != next->dest->width || bits.src_lo < 0 ||
        bits.src_hi > width || bits.src_hi - bits.src_lo != bits.dst_hi)
        return {};
    auto range = [](int lo, int hi) {
        return "[" + (hi > lo + 1 ? std::to_string(hi - 1) + ":" : "") + std::to_string(lo) + "]";
    };
    std::string missing;
    if (bits.src_hi < width)
        missing = range(bits.src_hi, width);
    if (bits.src_lo > 0)
        missing += (missing.empty() ? "" : ", ") + range(0, bits.src_lo);
    return missing;
}

std::string SyncVerifier::partialCopyEvidence(const FFEdge& edge, CrossingReport& row) const {
    const auto* first = edge.dest;
    const auto it = edges_from_.find(first);
    if (!first->nonblocking_copy || edge.has_comb_logic || edge.bit_mapping_missing || edge.indexed_write ||
        outputs_.contains(first) || first->drives_event_or_primitive || it == edges_from_.end() ||
        it->second.size() != 1 || ambiguous_ff_paths_.contains(first->hier_path))
        return {};
    const auto* next = it->second.front();
    const auto* second = next->dest;
    if (!second || second->masked_copy.input != first->hier_path || second->width != first->width ||
        !sameCaptureDomain(first->domain, second->domain) || sameCaptureDomain(edge.source->domain, second->domain) ||
        next->bit_mapping_missing || next->control_only || ambiguous_ff_paths_.contains(second->hier_path))
        return {};
    const auto& mask = second->masked_copy;
    const int width = first->width;
    if (std::ranges::none_of(edge.bit_routes, [&](const BitRoute& r) {
            return r.positional && !r.control && r.dst_lo == 0 && r.dst_hi == width;
        }))
        return {};
    const BitRoute whole{0, width, 0, width, false, true};
    const bool describeLanes =
        row.category == ViolationCategory::Violation && row.sync_type == SyncType::None && required_stages_ <= 2 &&
        !ambiguous_ff_paths_.contains(edge.source->hier_path) && !edge.source->storage_depth &&
        first->copied_from == edge.source && edge.bit_routes.size() == 1 && edge.bit_routes.front() == whole &&
        second->fanin_signals.size() == 2 && !next->indexed_write && !next->reconvergent && !next->bit_routes.empty() &&
        std::ranges::all_of(next->bit_routes, [](const BitRoute& r) {
            return r.positional && !r.control && r.src_lo == r.dst_lo && r.src_hi == r.dst_hi;
        });
    std::string copies, inversions;
    auto describe = [&](int lo, int hi, bool inverted = false) {
        if (lo == hi)
            return;
        if (describeLanes)
            row.lane_evidence.push_back({lo, lo, hi - lo, inverted ? "inverted" : "chain", second->hier_path});
        auto& ranges = inverted ? inversions : copies;
        if (!ranges.empty())
            ranges += ", ";
        ranges += "[" + std::to_string(hi - 1) + ":" + std::to_string(lo) + "]";
    };
    int cursor = 0;
    for (const auto& [lo, hi, inverted] : mask.affected) {
        describe(cursor, lo);
        if (inverted)
            describe(lo, hi, true);
        else if (describeLanes)
            row.lane_evidence.push_back({lo, lo, hi - lo, "unsafe", {}});
        cursor = hi;
    }
    describe(cursor, width);
    std::string note;
    if (!copies.empty())
        note = " Packed offsets " + copies + " have a second binary copy at " + second->hier_path + ".";
    if (!inversions.empty())
        note += " Packed offsets " + inversions + " are inverted by a constant XOR at " + second->hier_path + ".";
    return note;
}

// Count uses of first-stage slices, not result bits. A register split into
// several adjacent slices can still have exactly one copy across the whole run.
static void describeInputSlices(CrossingReport& row, const FFEdge& edge) {
    const int width = edge.source->width;
    std::map<int, int> changes{{width, 0}};
    int64_t total = 0;
    for (const auto& route : edge.bit_routes) {
        ++changes[route.src_lo];
        --changes[route.src_hi];
        total += route.src_hi - route.src_lo;
    }
    if (total != edge.dest->width)
        return;
    int lo = 0, copies = 0;
    for (auto [hi, delta] : changes) {
        if (delta == 0 && hi < width)
            continue;
        if (hi > lo)
            row.lane_evidence.push_back(
                {lo, lo, hi - lo, copies == 1 ? "chain" : "unsafe", copies == 1 ? edge.dest->hier_path : "", copies});
        copies += delta;
        lo = hi;
    }
}

// One fixed output slice bypasses the second stage. Only that slice
// loses isolation when the entire register otherwise has a direct copy.
static void describeInputTap(CrossingReport& row, const FFEdge& edge, const OutputRoute& tap) {
    const auto& bits = tap.bits;
    const int width = edge.source->width;
    if (!tap.operation.empty() || !bits.positional || bits.control || bits.src_lo < 0 || bits.src_hi > width ||
        bits.src_lo >= bits.src_hi || bits.src_hi - bits.src_lo != bits.dst_hi - bits.dst_lo ||
        bits.src_hi - bits.src_lo == width)
        return;
    if (bits.src_lo)
        row.lane_evidence.push_back({0, 0, bits.src_lo, "chain", edge.dest->hier_path});
    row.lane_evidence.push_back({bits.src_lo, bits.src_lo, bits.src_hi - bits.src_lo, "unsafe", tap.port});
    if (bits.src_hi < width)
        row.lane_evidence.push_back({bits.src_hi, bits.src_hi, width - bits.src_hi, "chain", edge.dest->hier_path});
    row.rationale += " Output " + tap.port + " observes part of the first stage before " + edge.dest->hier_path + ".";
}

void SyncVerifier::reviewSgdcPorts(std::vector<CrossingReport>& boundaries) const {
    const auto launchDomain = [&](const std::string& input) -> ClockDomain* {
        // SGDC binds a whole port even when the sampled expression selects one bit.
        const auto& ports = clock_db_->sgdc_port_clocks;
        const auto it = ports.find(input.substr(0, input.find('[')));
        return it == ports.end() ? nullptr : it->second;
    };
    // A shared input may have a mix of synchronized and unprotected branches.
    auto unconditional = [&](const FFNode* ff, bool first = false) {
        if (!ff || !ff->domain || ff->storage_depth || ff->self_shift || ambiguous_ff_paths_.contains(ff->hier_path))
            return false;
        if (first && ff->unconditional_logic_load && !ff->input_logic_sources.empty())
            return true;
        return isSingleSourceFF(ff) &&
               (!ff->slice_input.empty() ||
                (ff->nonblocking_copy && ff->copy_conditions.size() == 1 && ff->copy_conditions.front().empty()));
    };
    std::unordered_map<const FFNode*, const FFEdge*> partial;
    auto depth = [&](const FFNode* ff) {
        if (!unconditional(ff, true) || ff->partial_slices)
            return 0;
        std::unordered_set<const FFNode*> seen{ff};
        const BitRoute identity{0, ff->width, 0, ff->width, false, true};
        while (!outputs_.contains(ff) && !ff->drives_event_or_primitive) {
            const auto fanout = edges_from_.find(ff);
            if (fanout == edges_from_.end() || fanout->second.size() != 1)
                break;
            const auto* edge = fanout->second.front();
            const auto* next = edge->dest;
            // A regular graph edge may label a wire assignment as logic.
            // Require independent expression and bit evidence for every hop.
            if (!unconditional(next) || edge->bit_mapping_missing || edge->indexed_write || edge->control_only)
                break;
            const auto* route = edge->bit_routes.size() == 1 ? &edge->bit_routes.front() : nullptr;
            const bool ordered = next->copied_from == ff && route && *route == identity;
            const bool slices = !next->slice_input.empty() && next->slice_input == ff->hier_path &&
                                next->width == ff->width && !edge->reconvergent && !edge->bit_routes.empty() &&
                                std::ranges::all_of(edge->bit_routes, [](const BitRoute& route) {
                                    return route.positional && !route.control;
                                });
            // A scalar direct select can prove a single copied lane. It
            // cannot complete the synchronizer for the entire input bus.
            const bool single = ff->width > 1 && next->width == 1 && next->nonblocking_copy && !edge->has_comb_logic &&
                                !edge->reconvergent && edge->operation.empty() && route && route->src_lo >= 0 &&
                                route->src_lo < ff->width &&
                                *route == BitRoute{route->src_lo, route->src_lo + 1, 0, 1, false, true};
            if (single || (slices && next->partial_slices)) {
                if (seen.size() == 1 && required_stages_ <= 2 && sameCaptureDomain(ff->domain, next->domain))
                    partial.emplace(ff, edge);
                break;
            }
            if ((!ordered && !slices) ||
                (next->domain != ff->domain &&
                 std::ranges::any_of(
                     seen, [&](const auto* earlier) { return !sameCaptureDomain(earlier->domain, next->domain); })) ||
                !seen.insert(next).second)
                break;
            ff = next;
        }
        return static_cast<int>(seen.size());
    };
    std::unordered_set<const FFNode*> protectedInputs;
    const auto count = boundaries.size();
    for (const auto& ff : ff_nodes_) {
        if (ff->input_port.empty() && ff->input_logic_sources.empty())
            continue;
        const int stages = depth(ff.get());
        if (stages < required_stages_)
            continue;
        if (!ff->input_logic_sources.empty()) {
            // The first two registers are a structural witness only. Logic
            // ahead of them can still glitch, so do not credit this input.
            if (stages >= 2) {
                const auto* second = edges_from_.at(ff.get()).front()->dest;
                const auto uses = edges_from_.find(second);
                if (ff->input_logic_sources.size() == 1 && uses != edges_from_.end() &&
                    std::ranges::any_of(uses->second, [&](const FFEdge* edge) { return edge->dest == ff.get(); }))
                    continue;
                for (const auto& source : ff->input_logic_sources) {
                    auto& chain = boundaries.emplace_back();
                    chain.id = "INFO-PORT-0";
                    chain.rule = "Port_logic_chain";
                    chain.relationship = "port_boundary";
                    chain.source_signal = source;
                    chain.source_domain = launchDomain(source);
                    chain.dest_signal = ff->hier_path;
                    chain.dest_domain = ff->domain;
                    chain.path = {ff->hier_path, second->hier_path};
                    chain.rationale = "Input logic feeds an isolated first stage and a same-domain copy. "
                                      "The registers do not establish glitch-free sampling.";
                    chain.recommendation = "[Port_logic_chain] Check for transients before the first stage.";
                }
            }
            if (ff->input_logic_sources.size() != 2)
                continue;
            auto* first = launchDomain(ff->input_logic_sources.front());
            auto* second = launchDomain(ff->input_logic_sources.back());
            // A tag-pair exception can separate the two launches even
            // when both agree with the receiving clock.
            if (first && second && sameCaptureDomain(first, ff->domain) && sameCaptureDomain(second, ff->domain) &&
                sameCaptureDomain(first, second))
                continue;
            auto& hazard = boundaries.emplace_back();
            hazard.id = "VIOLATION-PORT-0";
            hazard.rule = "Ac_cdc02";
            hazard.relationship = "port_boundary";
            hazard.category = ViolationCategory::Violation;
            hazard.severity = Severity::High;
            hazard.source_signal = ff->input_logic_sources.front();
            hazard.source_domain = first;
            hazard.dest_signal = ff->hier_path;
            hazard.dest_domain = ff->domain;
            hazard.path = ff->input_logic_sources;
            hazard.rationale = "Multiple input ports combine before a synchronizer. A transient can be sampled.";
            hazard.recommendation = "[Ac_cdc02] Register the combined value before synchronization.";
            continue;
        }
        protectedInputs.insert(ff.get());
        auto& row = boundaries.emplace_back();
        row.id = "INFO-PORT-0";
        row.rule = "Port_sync";
        row.source_signal = ff->input_port;
        row.source_domain = launchDomain(ff->input_port);
        row.dest_signal = ff->hier_path;
        row.dest_domain = ff->domain;
        row.relationship = "port_boundary";
        row.sync_stages = stages;
        row.sync_type = flopChainSyncType(stages);
        row.rationale = ff->width == 1 ? "Scalar input reaches an isolated first stage followed by a same-domain copy."
                                       : "Every input bit has an isolated first stage and a same-domain copy. "
                                         "Independent chains do not establish bus coherence.";
        row.recommendation = "[Port_sync] Confirm the external source timing and pulse duration.";
    }
    for (size_t i = 0; i < count; ++i) {
        if (boundaries[i].rule == "Port_output") {
            auto& row = boundaries[i];
            if (row.dest_domain && !clock_db_->isAsynchronous(row.source_domain, row.dest_domain))
                continue;
            row.id = "VIOLATION-PORT-0";
            row.category = ViolationCategory::Violation;
            row.severity = Severity::High;
            continue;
        }
        if (boundaries[i].rule != "Port_input")
            continue;
        // Copy these before appending records to the same vector.
        const auto source = boundaries[i].source_signal;
        auto* external = boundaries[i].source_domain;
        const auto destinations = boundaries[i].path;
        bool allProtected = !destinations.empty();
        std::string busReceivers;
        std::vector<const FFNode*> fullChains, mixed;
        for (const auto& path : destinations) {
            const auto it = ff_by_path_.find(path);
            if (it == ff_by_path_.end()) {
                allProtected = false;
                continue;
            }
            const auto* ff = it->second;
            const auto* reset = clock_db_->declaredReset(*ff);
            if (reset) {
                const auto root = uniqueAliasRoot(ff->async_guard, reset_predecessors_, clock_db_, ambiguous_ff_paths_);
                if (reset->path == source || (root && root->path == source)) {
                    allProtected = false;
                    continue;
                }
            }
            if (protectedInputs.contains(ff)) {
                // Other listeners may split a whole-port capture into subranges.
                auto base = [](std::string_view name) { return name.substr(0, name.rfind('[')); };
                if (ff->input_port == source || (ff->width > 1 && base(ff->input_port) == base(source))) {
                    if (ff->width > 1) {
                        if (!busReceivers.empty())
                            busReceivers += ", ";
                        busReceivers += path;
                        if (ff->input_port == source)
                            fullChains.push_back(ff);
                    }
                    continue;
                }
            }
            allProtected = false;
            // An explicit asynchronous pair need not separate a third clock.
            const bool asyncInput = external && clock_db_->isAsynchronous(external, ff->domain);
            if (!asyncInput && std::ranges::none_of(destinations, [&](const auto& other) {
                    const auto peer = ff_by_path_.find(other);
                    return peer != ff_by_path_.end() && !sameCaptureDomain(ff->domain, peer->second->domain);
                }))
                continue;
            // Require a whole-bus operation before the second capture. A
            // missing proof or a partial copy alone does not show mixing.
            const FFEdge* whole = nullptr;
            if (ff->width > 1 && ff->input_port == source) {
                const auto fanout = edges_from_.find(ff);
                if (fanout != edges_from_.end() && std::ranges::any_of(fanout->second, [&](const FFEdge* edge) {
                        return edge->dest && sameCaptureDomain(ff->domain, edge->dest->domain) &&
                               !edge->operation.empty() && !edge->bit_mapping_missing && !edge->indexed_write &&
                               std::ranges::any_of(edge->bit_routes, [&](const BitRoute& route) {
                                   return !route.control && route.src_lo == 0 && route.src_hi == ff->width &&
                                          route.dst_hi - route.dst_lo == ff->width;
                               });
                    }))
                    mixed.push_back(ff);
                if (fanout != edges_from_.end() && fanout->second.size() == 1) {
                    const auto* edge = fanout->second.front();
                    const auto* next = edge->dest;
                    if (next && next->width == ff->width && sameCaptureDomain(ff->domain, next->domain) &&
                        !ambiguous_ff_paths_.contains(ff->hier_path) &&
                        !ambiguous_ff_paths_.contains(next->hier_path) && !edge->reconvergent && !edge->indexed_write &&
                        !edge->bit_mapping_missing && !edge->control_only && edge->bit_routes.size() == 1 &&
                        edge->bit_routes.front() == BitRoute{0, ff->width, 0, ff->width, false, true})
                        whole = edge;
                }
            }
            auto& hit = boundaries.emplace_back();
            hit.rule = "Port_unsync";
            hit.id = "VIOLATION-PORT-0";
            hit.category = ViolationCategory::Violation;
            hit.severity = Severity::High;
            hit.source_signal = source;
            hit.dest_signal = path;
            hit.source_domain = asyncInput ? external : nullptr;
            hit.dest_domain = ff->domain;
            hit.relationship = "port_boundary";
            if (const auto it = partial.find(ff); it != partial.end() && ff->input_port == source)
                describeInputSlices(hit, *it->second);
            hit.rationale = asyncInput ? "The SGDC input launch clock is asynchronous to this receiver."
                                       : "The same input bits reach independent domains.";
            hit.rationale += " This receiver lacks a proven synchronizer with an isolated first stage.";
            if (whole && (whole->operation == "^" || whole->operation == "|" || whole->operation == "&")) {
                hit.path = {path, whole->dest->hier_path};
                hit.rationale += " The full-width path to " + whole->dest->hier_path + " includes bitwise " +
                                 whole->operation + " logic.";
            } else if (whole && required_stages_ <= 2 && whole->dest->copied_from == ff &&
                       !ff->drives_event_or_primitive && unconditional(ff) && unconditional(whole->dest)) {
                const auto taps = outputs_.find(ff);
                if (taps != outputs_.end() && taps->second.size() == 1)
                    describeInputTap(hit, *whole, *taps->second.front());
            }
            hit.recommendation = "[Port_unsync] Check the input timing contract and synchronize this branch.";
        }
        for (const auto* chain : fullChains) {
            const auto peer = std::ranges::find_if(
                mixed, [&](const FFNode* ff) { return !sameCaptureDomain(chain->domain, ff->domain); });
            if (peer == mixed.end())
                continue;
            auto& bus = boundaries.emplace_back();
            bus.id = "CAUTION-PORT-0";
            bus.rule = "Bus_coherency";
            bus.category = ViolationCategory::Caution;
            bus.severity = Severity::Medium;
            bus.source_signal = source;
            bus.dest_signal = chain->hier_path;
            bus.dest_domain = chain->domain;
            bus.relationship = "port_boundary";
            bus.rationale = "Per-bit chains do not prove coherent arrival. Another domain uses the same bus "
                            "through logic after " +
                            (*peer)->hier_path + ".";
            bus.recommendation = "[Bus_coherency] Check inter-bit skew and source transition constraints.";
        }
        auto& row = boundaries[i];
        if (!busReceivers.empty()) {
            row.rationale +=
                ". Per-bit chains at " + busReceivers + " do not establish coherent arrival across the bus.";
            row.recommendation += " Verify bundle skew and the source transition protocol.";
        } else if (allProtected) {
            row.id = "INFO-PORT-0";
            row.category = ViolationCategory::Info;
            row.severity = Severity::None;
            row.rationale += ". Each first stage feeds an isolated same-domain synchronizer.";
        }
    }
}

bool SyncVerifier::missesRequiredStages(const CrossingReport& crossing) const {
    return crossing.sync_type != SyncType::None && crossing.sync_stages && *crossing.sync_stages < required_stages_;
}

const FFEdge* SyncVerifier::findEdge(const std::string& source_signal,
                                      const std::string& dest_signal) const {
    // Use ff_by_path_ to find the source FFNode, then edge_to_ for the edge
    auto ff_it = ff_by_path_.find(source_signal);
    if (ff_it == ff_by_path_.end()) return nullptr;

    auto edge_it = edge_to_.find(ff_it->second);
    if (edge_it == edge_to_.end())
        return nullptr;
    const auto dest_it = edge_it->second.find(dest_signal);
    return dest_it == edge_it->second.end() ? nullptr : dest_it->second;
}

void SyncVerifier::detectReconvergence() {
    // Group crossings by (source_domain, dest_domain) pair
    // Key: source_domain_name + "|" + dest_domain_name
    std::unordered_map<std::string, std::vector<size_t>> domain_pair_crossings;

    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!c.source_domain || !c.dest_domain) continue;
        // Data captured under a synchronized enable does not cross
        // independently of that enable (detectSyncedEnableCapture).
        if (c.sync_type == SyncType::MuxSync || c.relationship == "gated")
            continue;

        std::string key = c.source_domain->canonical_name + "|" +
                          c.dest_domain->canonical_name;
        domain_pair_crossings[key].push_back(i);
    }

    // For any pair with 2+ crossings, flag reconvergence
    for (auto& [key, indices] : domain_pair_crossings) {
        if (indices.size() < 2) {
            const auto& c = crossings_[indices.front()];
            auto declared = [](const ClockDomain* d) { return d->source && !d->source->sgdc_domain.empty(); };
            if (!declared(c.source_domain) && !declared(c.dest_domain))
                continue;
            if (std::ranges::none_of(domain_pair_crossings, [&](const auto& other) {
                    const auto& peer = crossings_[other.second.front()];
                    return &peer != &c && sameCaptureDomain(c.source_domain, peer.source_domain) &&
                           sameCaptureDomain(c.dest_domain, peer.dest_domain);
                }))
                continue;
        }

        for (auto idx : indices) {
            auto& c = crossings_[idx];
            // Only downgrade synced crossings to CAUTION, don't touch VIOLATIONs
            if (c.sync_type != SyncType::None) {
                // Preserve a more specific rule already set by an earlier
                // pass (e.g. detectCombBeforeSync's Ac_cdc02). Reconvergence
                // is the catch-all for "two synced bits land in the same
                // dest domain" -- if a crossing already has a precise
                // diagnosis, the user should see that, not a generic
                // reconvergence label.
                if (!c.rule.empty() && c.rule != "Ac_cdc01" &&
                    c.rule != "Ac_cdc03") {
                    continue;
                }
                c.category = ViolationCategory::Caution;
                c.severity = Severity::Medium;
                c.id = "CAUTION-" + std::to_string(++caution_counter_);
                c.rule = "Ac_cdc03";
                c.recommendation = "[Ac_cdc03] Reconvergence risk: multiple signals from same "
                    "source domain cross independently. Consider gray code or handshake.";
            }
        }
    }
}

void SyncVerifier::detectCombBeforeSync() {
    for (auto& crossing : crossings_) {
        if (crossing.relationship == "gated")
            continue;
        // Find the edge for this crossing
        const FFEdge* edge = findEdge(crossing.source_signal, crossing.dest_signal);
        if (!edge)
            continue;
        if (extended_checks_) {
            if (edge->mux_select)
                crossing.rationale += " Capture mux-select=" + crossing.source_signal + ".";
            if (edge->reconvergent)
                crossing.rationale += " Multiple paths from reconvergent-source=" + crossing.source_signal + ".";
            if (edge->has_comb_logic && !edge->operation.empty())
                crossing.rationale += " Pre-capture op=" + edge->operation + ".";
        }
        // A run-time index in front of a synchronizer is a multiplexer.
        if (!edge->has_comb_logic && !(edge->indexed_read && isFlopChainSync(crossing.sync_type)))
            continue;

        // Logic in front of a crossing with no synchronizer at all adds a
        // glitch hazard to the missing synchronizer: the crossing stays an
        // Ac_cdc01 VIOLATION and the recommendation names both.
        if (crossing.sync_type == SyncType::None && crossing.category == ViolationCategory::Violation) {
            crossing.recommendation += "; [Ac_cdc02, Ac_glitch01] combinational logic also feeds this crossing: "
                                       "register the value in the source domain before synchronizing it";
            continue;
        }

        // The same holds for a CAUTION with no synchronizer -- a
        // related-clock (divided/same-source) or exclusive-clock transfer.
        // There is no sync FF for the logic to sit in front of, so
        // relabeling it Ac_cdc02 ("logic before sync FF") hides the clock
        // relationship that is the actual finding (and drops hints the
        // detector attached, e.g. Ac_cdc08 fast-to-slow). Keep the
        // detector's rule and recommendation; name the logic as the
        // secondary hazard it is. Category is unchanged either way.
        if (crossing.sync_type == SyncType::None && crossing.category == ViolationCategory::Caution) {
            crossing.recommendation += "; [Ac_cdc02, Ac_glitch01] combinational logic also feeds this crossing, "
                                       "so the launch value can glitch near the destination edge: keep the path "
                                       "timing-closed or register the value in the source domain";
            continue;
        }

        // Otherwise the logic is the finding: a synchronizer (or a crossing
        // the detector did not call a VIOLATION) fed through logic.
        crossing.category = ViolationCategory::Caution;
        crossing.severity = Severity::Medium;
        if (crossing.id.find("CAUTION") == std::string::npos)
            crossing.id = "CAUTION-" + std::to_string(++caution_counter_);
        crossing.rule = "Ac_cdc02";
        crossing.recommendation = "[Ac_cdc02, Ac_glitch01] Combinational logic before sync FF introduces "
                                  "glitch risk. Drive synchronizer input directly from a source-domain FF.";
    }
}

void SyncVerifier::detectResetSyncIssues() {
    // A synchronized data path does not synchronize a separate async reset
    // pin. Trace that reset backwards through direct aliases and simple
    // one-bit inversions; require one FF driver and unambiguous polarity.
    // Matching only a signal's leaf name is unsound.
    AliasPredecessors indexedFieldPredecessors;
    if (clock_db_) {
        for (const auto& [source, destinations] : clock_db_->reset_indexed_field_aliases) {
            for (const auto& dest : destinations)
                indexedFieldPredecessors[dest].emplace_back(source, false);
        }
    }
    std::unordered_map<std::string, std::optional<ResolvedFFDriver>> reset_driver_cache;
    auto findResetDriver = [&](const std::string& resetPath) -> std::optional<ResolvedFFDriver> {
        if (auto cached = reset_driver_cache.find(resetPath); cached != reset_driver_cache.end())
            return cached->second;
        auto resolved =
            findUniqueFFDriver(resetPath, ff_by_path_, reset_predecessors_, ambiguous_ff_paths_,
                               clock_db_ ? &clock_db_->reset_mux_inputs : nullptr, &indexedFieldPredecessors);
        reset_driver_cache.emplace(resetPath, resolved);
        return resolved;
    };

    // The path of the scope around the flop is not the path of the pin in a generate block.
    auto resetPin = [](const FFNode& ff) -> const std::string& {
        if (!ff.reset)
            return ff.async_guard.path;
        return ff.reset->declared_path.empty() ? ff.reset->hier_path : ff.reset->declared_path;
    };

    // Build index for existing crossings: "source|dest" -> index
    std::unordered_map<std::string, size_t> crossing_index;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        crossing_index[crossings_[i].source_signal + "|" + crossings_[i].dest_signal] = i;
    }

    // The textbook async-assert / sync-deassert reset synchronizer is itself
    // asynchronously reset by the foreign signal: stage 1 loads a constant
    // and each later stage plainly copies the previous one, all under the
    // same foreign async reset. Those stages are the protection, not the
    // defect, so a chain of at least two of them is exempt below. A lone
    // constant-load flop is only one stage and stays reported, as does any
    // functional flop (its data is not a constant or a copy of a stage).
    // The driver plus the driver level that asserts this pin: stages of
    // one chain must agree on it, or the edge that asserts one stage
    // releases the next and deassertion is not synchronized.
    struct ResetDriver {
        const FFNode* ff;
        bool asserted_level;
        bool operator==(const ResetDriver&) const = default;
    };
    auto uniqueRoute = [&](const std::string& path, const ResolvedFFDriver& expected) {
        const auto root = uniqueAliasRoot({path, true}, reset_predecessors_, clock_db_, ambiguous_ff_paths_);
        const auto it = root ? ff_by_path_.find(root->path) : ff_by_path_.end();
        return it != ff_by_path_.end() && it->second == expected.ff && root->high != expected.inverted;
    };
    std::unordered_map<const FFNode*, ResetDriver> reset_driver_of;
    for (const auto& ff : ff_nodes_) {
        if (!ff->reset_stage || ambiguous_ff_paths_.contains(ff->hier_path))
            continue;
        const auto* pin = ff->reset;
        if (pin ? !pin->is_async : ff->async_guard.path.empty())
            continue;
        const auto& path = resetPin(*ff);
        if (const auto resolution = findResetDriver(path)) {
            if (!uniqueRoute(path, *resolution))
                continue;
            const bool pin_asserted = pin ? pin->polarity == ResetSignal::Polarity::ActiveHigh : ff->async_guard.high;
            reset_driver_of[ff.get()] = {resolution->ff, pin_asserted != resolution->inverted};
        }
    }
    std::unordered_map<const FFNode*, const FFNode*> stage_predecessor;
    for (const auto& edge : edges_) {
        if (!edge.source || !edge.dest || edge.has_comb_logic || edge.control_only)
            continue;
        const FFNode* dest = edge.dest;
        if (!dest->plain_capture || !sameCaptureDomain(edge.source->domain, dest->domain))
            continue;
        const auto driver = reset_driver_of.find(dest);
        const auto pred_driver = reset_driver_of.find(edge.source);
        if (driver == reset_driver_of.end() || pred_driver == reset_driver_of.end() ||
            driver->second != pred_driver->second || edge.indexed_write ||
            dest->reset_stage->asserted_value != edge.source->reset_stage->asserted_value ||
            (dest->reset_stage->input != edge.source->reset_stage->lane &&
             !uniqueRoute(dest->reset_stage->input, {edge.source, false})))
            continue;
        // A plain copy has one data source; a second candidate means the
        // copy source is not established.
        if (const auto [it, inserted] = stage_predecessor.emplace(dest, edge.source);
            !inserted && it->second != edge.source)
            it->second = nullptr;
    }
    std::unordered_map<const FFNode*, int> stage_depth;
    std::function<int(const FFNode*, std::unordered_set<const FFNode*>&)> depthOf =
        [&](const FFNode* ff, std::unordered_set<const FFNode*>& visiting) -> int {
        if (const auto it = stage_depth.find(ff); it != stage_depth.end())
            return it->second;
        if (!visiting.insert(ff).second)
            return 0; // a ring of copies has no constant-load first stage
        int depth = 0;
        if (reset_driver_of.contains(ff) && ff->reset_stage->input.empty()) {
            // Only the second stage may observe the first stage's release.
            const auto fanout = edges_from_.find(ff);
            if (fanout != edges_from_.end() && fanout->second.size() == 1 && !outputs_.contains(ff) &&
                !ff->drives_event_or_primitive)
                depth = 1;
        } else if (const auto it = stage_predecessor.find(ff); it != stage_predecessor.end() && it->second != nullptr) {
            if (const int pred = depthOf(it->second, visiting); pred > 0)
                depth = pred + 1;
        }
        visiting.erase(ff);
        stage_depth[ff] = depth;
        return depth;
    };
    std::unordered_set<const FFNode*> protected_stages;
    for (const auto& ff : ff_nodes_) {
        std::unordered_set<const FFNode*> visiting;
        if (depthOf(ff.get(), visiting) >= 2) {
            protected_stages.insert(ff.get());
            if (const auto it = stage_predecessor.find(ff.get()); it != stage_predecessor.end() && it->second)
                protected_stages.insert(it->second);
        }
    }

    std::unordered_set<size_t> reset_controls;
    for (auto& ff : ff_nodes_) {
        auto* reset = ff->reset;
        if (!reset && ff->async_guard.path.empty())
            continue;
        const auto resolution = findResetDriver(resetPin(*ff));
        const FFNode* reset_source_ff = resolution ? resolution->ff : nullptr;
        if (reset) {
            reset->driver_ff_path.clear();
            reset->source_domain.clear();
            reset->driver_inverted.reset();
            if (reset_source_ff && reset_source_ff->domain) {
                reset->driver_ff_path = reset_source_ff->hier_path;
                reset->source_domain = reset_source_ff->domain->canonical_name;
                reset->driver_inverted = resolution->inverted;
            }
        }
        if ((reset && !reset->is_async) || !ff->domain || !reset_source_ff || !reset_source_ff->domain ||
            sameCaptureDomain(reset_source_ff->domain, ff->domain))
            continue;
        if (reset && protected_stages.contains(ff.get()))
            continue;

        const std::string pair_key = reset_source_ff->hier_path + "|" + ff->hier_path;
        auto cx_it = crossing_index.find(pair_key);
        if (!reset) {
            // The connectivity walk retains unnamed guards. Remove only
            // the proven release pin, never an independent data use.
            const auto* edge = findEdge(reset_source_ff->hier_path, ff->hier_path);
            if (cx_it == crossing_index.end() || !edge || edge->dest != ff.get() || !edge->control_only)
                continue;
            const auto& report = crossings_[cx_it->second];
            if (report.rule != "Ac_cdc01")
                continue;
            if (protected_stages.contains(ff.get())) {
                reset_controls.insert(cx_it->second);
                continue;
            }
            if (report.category != ViolationCategory::Violation || !uniqueRoute(ff->async_guard.path, *resolution))
                continue;
        }
        const std::string recommendation =
            "[Ac_cdc06] FF-generated async reset crosses clock domains without a destination-domain "
            "reset synchronizer; deassertion is not aligned with the destination clock. "
            "Use async-assert, sync-deassert (or waive a reviewed quasi-static reset).";
        const std::string rationale =
            "A unique FF driver reaches this asynchronous reset through a structurally resolved route "
            "(possibly an indexed bit, fixed mux choice, or one-bit inversion), and this flop is not a "
            "stage of a constant-load reset synchronizer chain; a separate data synchronizer "
            "does not validate reset deassertion.";
        if (cx_it != crossing_index.end()) {
            auto& c = crossings_[cx_it->second];
            c.category = ViolationCategory::Violation;
            c.severity = Severity::High;
            if (!c.id.starts_with("VIOLATION-"))
                c.id = "VIOLATION-" + std::to_string(++violation_counter_);
            c.sync_type = SyncType::None;
            c.sync_stages.reset();
            c.rule = "Ac_cdc06";
            c.recommendation = recommendation;
            c.rationale = rationale;
        } else {
            CrossingReport report;
            report.source_domain = reset_source_ff->domain;
            report.dest_domain = ff->domain;
            report.source_signal = reset_source_ff->hier_path;
            report.dest_signal = ff->hier_path;
            report.sync_type = SyncType::None;
            report.category = ViolationCategory::Violation;
            report.severity = Severity::High;
            report.id = "VIOLATION-" + std::to_string(++violation_counter_);
            report.rule = "Ac_cdc06";
            report.recommendation = recommendation;
            report.rationale = rationale;
            crossing_index[pair_key] = crossings_.size();
            crossings_.push_back(std::move(report));
        }
    }
    // Short-chain checks still use the original detector ID by index.
    if (!reset_controls.empty()) {
        auto removeControls = [&](auto& rows) {
            size_t kept = 0;
            for (size_t i = 0; i < rows.size(); ++i) {
                if (reset_controls.contains(i))
                    continue;
                if (kept != i)
                    rows[kept] = std::move(rows[i]);
                ++kept;
            }
            rows.resize(kept);
        };
        removeControls(crossings_);
        removeControls(detector_ids_);
    }
}

void SyncVerifier::analyze(slang::ast::Compilation* compilation) {
    modelPointers(compilation);
    // Build hash indexes for O(1) lookups
    ff_by_path_.clear();
    ambiguous_ff_paths_.clear();
    for (auto& ff : ff_nodes_) {
        const auto [it, inserted] = ff_by_path_.try_emplace(ff->hier_path, ff.get());
        if (inserted)
            continue;
        ambiguous_ff_paths_.insert(ff->hier_path);
        // Always blocks can declare different registers with one path, or write one register from two
        // clocks. The path identifies none of these flops.
        const auto* prior = it->second;
        it->second = prior && (!prior->variable || !ff->variable) ? ff.get() : nullptr;
    }
    std::erase_if(ff_by_path_, [](const auto& entry) { return !entry.second; });
    ff_by_declared_path_.clear();
    for (auto& ff : ff_nodes_) {
        if (ff->declared_path.empty())
            continue;
        const auto [it, inserted] = ff_by_declared_path_.emplace(ff->declared_path, ff.get());
        if (!inserted)
            it->second = nullptr;
    }
    // A reset or clock pin names a register by its declaration, also if a generate block writes it.
    for (const auto& [path, ff] : ff_by_declared_path_)
        if (ff && !ambiguous_ff_paths_.contains(path))
            ff_by_path_.try_emplace(path, ff);
    edges_from_.clear();
    data_to_.clear();
    edge_to_.clear();
    mixtures_.clear();
    one_source_.clear();
    held_.clear();
    std::unordered_map<const FFNode*, std::vector<const FFEdge*>> guards_to;
    for (auto& edge : edges_) {
        if (edge.source) {
            edges_from_[edge.source].push_back(&edge);
            if (edge.dest)
                edge_to_[edge.source].try_emplace(edge.dest->hier_path, &edge);
            if (edge.dest && !edge.control_only)
                data_to_[edge.dest].push_back(&edge);
            // A guard wire can hide several FFs. Keep a mapped control
            // driver for scalar loads even when no unique alias exists.
            const auto* dest = edge.dest;
            if (edge.control_only && dest && dest->width == 1 && dest->plain_capture &&
                !dest->load_condition_reads.empty() && !edge.indexed_read && !edge.indexed_write &&
                !edge.bit_mapping_partial && std::ranges::any_of(edge.bit_routes, &BitRoute::control) &&
                !ambiguous_ff_paths_.contains(edge.source->hier_path))
                guards_to[dest].push_back(&edge);
        }
    }

    // IDs assigned here continue after the detector's VIOLATION-N numbering.
    violation_counter_ = 0;
    detector_ids_.clear();
    for (const auto& crossing : crossings_) {
        detector_ids_.push_back(crossing.id);
        constexpr std::string_view prefix = "VIOLATION-";
        if (!crossing.id.starts_with(prefix))
            continue;
        const std::string digits = crossing.id.substr(prefix.size());
        if (!digits.empty() &&
            std::all_of(digits.begin(), digits.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; }))
            violation_counter_ = std::max(violation_counter_, std::stoi(digits));
    }

    // Keep reset-only arcs out of the selector walk.
    AliasPredecessors direct;
    if (clock_db_)
        addPredecessors(direct, clock_db_->directed_aliases);
    auto controlEdge = [&](const std::string& path, const FFNode& dest,
                           const slang::ast::ValueSymbol* selector = nullptr) -> const FFEdge* {
        if (!direct.contains(path)) {
            const auto* gate = findEdge(path, dest.hier_path);
            return gate && (!selector || (gate->source && gate->source->variable == selector)) ? gate : nullptr;
        }
        const auto root = uniqueAliasRoot({path, true}, direct, clock_db_, ambiguous_ff_paths_);
        const auto* gate = root ? findEdge(root->path, dest.hier_path) : nullptr;
        if (!gate || !gate->source || !gate->source->variable ||
            (selector && !selector->getType().isMatching(gate->source->variable->getType())))
            return nullptr;
        return gate;
    };

    // Gray encoding and async reset checks use the same reset aliases.
    reset_predecessors_ = direct;
    if (clock_db_) {
        addPredecessors(reset_predecessors_, clock_db_->reset_inversions, true);
        addPredecessors(reset_predecessors_, clock_db_->reset_selected_aliases);
    }

    // What never arrives does not feed a first stage, such as a value that a tied wire deselects.
    std::unordered_set<const FFEdge*> absent;
    std::unordered_set<const FFNode*> stages_seen;
    std::unordered_map<const FFNode*, bool> memories;
    auto inMemory = [&](const FFNode& ff) {
        const auto [known, added] = memories.try_emplace(&ff);
        if (added)
            known->second = isMemory(ff);
        return known->second;
    };
    for (const auto& crossing : crossings_) {
        const auto found = ff_by_path_.find(crossing.dest_signal);
        if (found == ff_by_path_.end() || !stages_seen.insert(found->second).second)
            continue;
        const auto& dest = *found->second;
        const auto it = data_to_.find(&dest);
        const bool one_name = mixesOneName(dest), one_input = it != data_to_.end() && it->second.size() == 1;
        if (it == data_to_.end() || !(one_name || (!one_input && isMixture(dest))))
            continue;
        if (one_input && inMemory(*it->second[0]->source)) {
            one_source_.insert(&dest);
            continue;
        }
        const auto reach = absentInputs(it->second, one_name);
        if (!reach)
            continue;
        // An only input that never arrives is no mixture, either.
        if (!one_input)
            absent.insert(reach->absent.begin(), reach->absent.end());
        std::erase_if(it->second, [&](const FFEdge* input) { return absent.contains(input); });
        mixtures_.erase(&dest);
        // A loop can give each bit another element of an array. Its routes do not tell which one.
        if (!reach->shared && one_name &&
            (one_input || (!dest.self_shift && dest.own_routes.empty() && dest.outside_data.empty())))
            one_source_.insert(&dest);
    }

    // A recognized synchronizer is INFO. A chain short of --sync-stages
    // keeps its current id for now: later phases may re-label it (gray
    // code, handshake, mux sync, ...), and enforceRequiredStages()
    // decides its final category once they have run.
    auto recognize = [&](CrossingReport& crossing) {
        crossing.category = ViolationCategory::Info;
        crossing.severity = Severity::Info;
        crossing.recommendation.clear();
        if (!missesRequiredStages(crossing))
            crossing.id = "INFO-" + std::to_string(++info_counter_);
    };

    // Phase 1: Detect sync patterns (existing)
    for (auto& crossing : crossings_) {
        // Ac_cdc05 records describe a flop's clock, not a data transfer; a
        // downstream flop chain must not turn them into a "synchronized" INFO.
        // A pipeline on a gated branch has no asynchronous stage requirement.
        if (crossing.rule == "Ac_cdc05" || crossing.relationship == "gated")
            continue;

        // Copying a captured value never copies its address or enable.
        const auto* edge = findEdge(crossing.source_signal, crossing.dest_signal);
        if (edge && edge->control_only)
            continue;

        // Find the dest FF node for this crossing via hash index
        const FFNode* dest_ff = nullptr;
        auto it = ff_by_path_.find(crossing.dest_signal);
        if (it != ff_by_path_.end()) {
            dest_ff = it->second;
        }

        crossing.sync_type = SyncType::None;
        crossing.sync_stages.reset();
        if (std::ranges::any_of(std::array{&crossing.source_signal, &crossing.dest_signal}, [&](const auto* path) {
                return ambiguous_ff_paths_.contains(*path) && !ff_by_path_.contains(*path);
            })) {
            crossing.rationale += " Several registers have this path, so no synchronizer can be matched to it.";
            continue;
        }
        // One source can supply both write data and the enable. A copy
        // of the data does not establish a synchronizer for that enable.
        if (edge && edge->indexed_write && !(dest_ff && dest_ff->proven_shift)) {
            crossing.rationale += " A runtime write address selects the receiving storage.";
            continue;
        }
        const bool control = edge && std::ranges::any_of(edge->bit_routes, &BitRoute::control);
        // A combinational dependency with no mapped bits can be a guard
        // rather than data. A copy downstream cannot resolve that ambiguity.
        const bool unresolved = edge && edge->has_comb_logic && edge->bit_mapping_missing;
        bool multiple =
            absent.contains(edge) ||
            (dest_ff && (dest_ff->self_shift ? mixesOneName(*dest_ff) : dest_ff->overlaps || isMixture(*dest_ff)));
        const FFEdge* selected_gate = nullptr;
        if (dest_ff && dest_ff->selected_copy.selector && edge && !dest_ff->overlaps && dest_ff->width == 1 &&
            edge->source && edge->source->variable == dest_ff->selected_copy.data) {
            // Accept a selected copy only with a direct, independent control
            // edge from a register in the receiving clock domain.
            const auto* selector = dest_ff->selected_copy.selector;
            const auto* gate = controlEdge(selector->getHierarchicalPath(), *dest_ff, selector);
            selected_gate = gate;
            multiple = !gate || !gate->source || gate->dest != dest_ff || !gate->source->domain || !dest_ff->domain ||
                       gate->bit_mapping_partial || gate->bit_mapping_missing || gate->bit_routes.empty() ||
                       !std::ranges::all_of(gate->bit_routes, &BitRoute::control);
        }
        // An intermediate wire can hide multiple inputs from the first
        // flop's syntactic fan-in. Use the bit graph for scalar logic.
        if (const auto it = data_to_.find(dest_ff);
            it != data_to_.end() && dest_ff->width == 1 && it->second.size() == 2 &&
            dest_ff->fanin_signals.size() <= 2 && edge &&
            (edge->operation == "^" || edge->operation == "|" || edge->operation == "&") &&
            std::ranges::all_of(it->second, [&](const FFEdge* input) {
                return input->has_comb_logic && input->operation == edge->operation && input->bit_routes.size() == 1 &&
                       !input->bit_routes.front().control;
            })) {
            // Combining launch bits still warrants Ac_cdc02. Mixing a
            // second domain into the first stage is not a clean capture.
            multiple = !sameCaptureDomain(it->second.front()->source->domain, it->second.back()->source->domain);
        }
        const auto* inverter = crossing.relationship == "asynchronous" ? invertingStage(edge) : nullptr;
        int stages = control || unresolved || multiple ? 0 : countSyncStages(dest_ff, edge, inverter);
        // Procedural guards and mux selectors have different syntax but
        // both feed the first D pin. A downstream copy cannot synchronize
        // a second launch domain controlling which value is sampled.
        if (stages >= 2 && dest_ff && dest_ff->width == 1 && dest_ff->domain &&
            (dest_ff->plain_capture || selected_gate)) {
            const FFEdge* conflict = nullptr;
            auto consider = [&](const FFEdge* gate) {
                if (gate && gate->dest == dest_ff && gate->source && gate->source->domain &&
                    !sameCaptureDomain(gate->source->domain, dest_ff->domain) &&
                    (gate->control_only || std::ranges::any_of(gate->bit_routes, &BitRoute::control)) &&
                    (!conflict || gate->source->hier_path < conflict->source->hier_path) && !selectorAbsent(*gate))
                    conflict = gate;
            };
            if (selected_gate) {
                consider(selected_gate);
            } else {
                if (const auto it = guards_to.find(dest_ff); it != guards_to.end())
                    for (const auto* gate : it->second)
                        consider(gate);
                // Keep direct evidence when a control has no complete bit mapping.
                if (!conflict)
                    for (const auto& path : dest_ff->load_condition_reads)
                        consider(controlEdge(path, *dest_ff));
            }
            if (conflict) {
                explainSelector(crossing, *conflict->source, *dest_ff);
                stages = 0;
            }
        }
        if (stages >= 2) {
            crossing.sync_stages = stages;
            crossing.sync_type = flopChainSyncType(stages);
            if (edge && edge->bit_mapping_partial && edge->bit_mapping_missing && dest_ff->width > 1) {
                if (auto lane = directCaptureBit(*edge))
                    crossing.rationale += " The next-state equation confirms a copy through first-stage bit offset " +
                                          std::to_string(*lane) + " despite the partial trace.";
            }
            if (inverter)
                crossing.rationale += " A single scalar inverter feeds " + inverter->dest->hier_path +
                                      " from the isolated first stage. Verify inverted polarity and physical "
                                      "delay between stages, including metastability resolution time.";
        } else if (unresolved) {
            crossing.rationale +=
                " Cannot establish a capture through combinational logic with unresolved bit mapping.";
        } else if (control) {
            crossing.rationale +=
                " The traced input controls capture. Copying the result does not synchronize the control.";
        } else if (stages == 1 && edge && edge->bit_mapping_partial && edge->bit_mapping_missing &&
                   dest_ff->width > 1 && findNextFF(dest_ff)) {
            if (auto lane = directCaptureBit(*edge))
                crossing.rationale += " The next-state equation places this source at first-stage bit offset " +
                                      std::to_string(*lane) + ". The next flop samples a different bit.";
            else
                crossing.rationale += " Bit tracing was incomplete. No second-stage copy of this input was verified.";
        } else if (const auto* next = stages == 1 ? findNextFF(dest_ff) : nullptr) {
            if (sameCaptureDomain(crossing.source_domain, next->domain))
                crossing.rationale += " The next flop returns to the launch domain.";
            else
                crossing.rationale += " The next flop samples a different bit of the first stage.";
        }

        // A registered synchronizer cell is trusted as an opaque synchronizer
        // when no structural pattern already explains the capture.
        if (crossing.sync_type == SyncType::None && dest_ff &&
            (crossing.category == ViolationCategory::Violation || crossing.category == ViolationCategory::Caution)) {
            if (const auto* cell = enclosingSyncCell(crossing)) {
                crossing.sync_type = SyncType::SyncCell;
                crossing.rationale = "Destination is captured inside registered synchronizer cell instance " +
                                     cell->path + "; the cell is trusted as an opaque synchronizer.";
                if (cell->rule)
                    crossing.rationale +=
                        " Assumed by SGDC sync_cell at line " + std::to_string(cell->rule->line) + ".";
            }
        }

        if (stages == 1 && crossing.sync_type == SyncType::None && dest_ff && edge && !edge->bit_mapping_partial &&
            edge->bit_routes.size() == 1 && edge->bit_routes.front().positional &&
            edge->bit_routes.front().dst_hi - edge->bit_routes.front().dst_lo == 1 && dest_ff->width > 1) {
            if (const auto out = edges_from_.find(dest_ff); out != edges_from_.end())
                for (const auto* reader : out->second)
                    if (reader->dest && reader->dest != dest_ff &&
                        sameCaptureDomain(dest_ff->domain, reader->dest->domain))
                        explainStageRead(crossing, *reader, edge->bit_routes.front().dst_lo, nullptr);
        }

        if (crossing.sync_type != SyncType::None)
            recognize(crossing);
    }

    // Phase 2: Detect combinational logic before sync FF
    detectCombBeforeSync();

    // Phase 2b: Data captured under a synchronized enable (before
    // reconvergence, which does not count it as an independent crossing).
    detectSyncedEnableCapture();

    // Phase 2c: A first stage that keeps its value in writing, as `s <= en ? d : s;` does. If a synchronized enable
    // loads it, phase 2b has the better answer, as phase 5b has for the word of a FIFO.
    for (auto& crossing : crossings_) {
        const auto* edge = findEdge(crossing.source_signal, crossing.dest_signal);
        if (crossing.category != ViolationCategory::Violation || crossing.sync_type != SyncType::None ||
            crossing.rule != "Ac_cdc01" || !edge || edge->control_only || edge->indexed_write || absent.contains(edge))
            continue;
        const auto& dest = *edge->dest;
        if (!held_.contains(&dest)) {
            if (!holdsBetweenLoads(dest) || inMemory(*edge->source))
                continue;
            held_.insert(&dest);
            mixtures_.erase(&dest);
        }
        if (const int stages = isMixture(dest) ? 0 : countSyncStages(&dest, edge, nullptr); stages >= 2) {
            crossing.sync_stages = stages;
            crossing.sync_type = flopChainSyncType(stages);
            recognize(crossing);
        }
    }

    // Phase 3: Detect reconvergence. Bit-level analysis only flags
    // crossings whose bits actually meet downstream; the legacy
    // domain-pair grouping flagged every synced crossing sharing a
    // (source, dest) domain pair, so clean independent channels
    // produced one CAUTION each.
    auto reductions = detectBitReconvergence();
    if (!extended_checks_)
        detectLegacyBusCrossings();

    // Phase 4: Detect reset synchronizer issues
    detectResetSyncIssues();

    // Phase 5: Detect advanced synchronizer patterns (upgrade TwoFF/ThreeFF)
    detectGrayCodePattern();
    // Phase 5b: Recognize async-FIFO structures (annotation only). Needs
    // reset_predecessors_ for gray proof, so it runs before the clear.
    detectAsyncFifoStructures();
    // SGDC port review also needs the physical driver of a local reset.
    if (!extended_checks_ || !clock_db_ || clock_db_->sgdc_reset_pins.empty())
        reset_predecessors_.clear();
    detectHandshakePattern();
    detectPulseSyncPattern();

    // Phase 6: Detect fan-out before sync completion
    const auto unclear = detectFanoutBeforeSync();

    // Phase 7: Detect Johnson counter pattern (before non-pow2 check,
    // since Johnson counters are valid for non-pow2 depths)
    detectJohnsonCounter();

    // Phase 8: Detect non-power-of-2 FIFO depth
    detectNonPow2FIFO();

    // Phase 9: Detect clock used as data [Ac_cdc09]
    detectClockAsData();

    // Phase 10: Detect registered data used as an undeclared clock [Ac_cdc10]
    detectDataAsClock();

    // Phase 11: Detect same signal crossing to multiple domains [Ac_cdc11]
    detectMultiDomainCrossing();

    // Phase 12: Detect quasi-static signals [Ac_cdc12]
    detectQuasiStaticSignals();

    // Phase 12b: Recognized async-FIFO storage data path (phase 5b
    // annotation) is INFO unless a write guard mismatch raises Ac_cdc13.
    propagateAsyncFifoStorage();
    modelPointers(nullptr);

    // Phase 12c: Held-data/control traces into a recognized req/ack
    // primitive's destination FSM are INFO handshake, not independent
    // VIOLATIONs (see propagateReqAckControl).
    propagateReqAckControl();

    // Phase 12d: Recognized prim_lc_sender -> prim_lc_sync multirail
    // transfer is INFO multirail, not a wide-bus Ac_cdc04 CAUTION (see
    // recognizeLcMultirailSync).
    recognizeLcMultirailSync();

    // Phase 12e: Recognized alert differential pair into
    // prim_diff_decode is INFO diff_pair, not a wide-bus Ac_cdc04
    // CAUTION (see recognizeAlertDiffPairSync).
    recognizeAlertDiffPairSync();

    // Phase 12f: What phase 6 could not follow, after the phases that give a chain another label or text.
    for (const auto& [row, second] : unclear) {
        auto& crossing = crossings_[row];
        const auto advice = "Check that " + second->hier_path +
                            " reads no bit of the first stage more than once; svlens could not tell.";
        if (crossing.category != ViolationCategory::Info) {
            crossing.recommendation += (crossing.recommendation.ends_with('.') ? " " : ". ") + advice;
            continue;
        }
        crossing.category = ViolationCategory::Caution;
        crossing.severity = Severity::Medium;
        crossing.id = "CAUTION-" + std::to_string(++caution_counter_);
        crossing.rule = "Ac_cdc05";
        crossing.recommendation = "[Ac_cdc05] " + advice;
    }

    // Phase 13: --sync-stages is a requirement, so a short chain stays a
    // VIOLATION whatever review hint a later phase attached to it.
    enforceRequiredStages();

    // Phase 14: a synchronized enable says when the data is captured, not
    // that the source still holds it by then. An Ac_cdc12 record repeats a crossing.
    for (auto& crossing : crossings_) {
        if (crossing.sync_type == SyncType::MuxSync && crossing.rule != "Ac_cdc12" &&
            (crossing.category == ViolationCategory::Info || crossing.category == ViolationCategory::Caution))
            applyHoldCheck(crossing, {.reason = "The source register's load condition was not analyzed."});
    }
    for (auto& hit : reductions)
        crossings_.push_back(std::move(hit));
}

void SyncVerifier::detectLegacyBusCrossings() {
    // Phase 3b: Detect wide-bus crossings without gray code or handshake.
    // Bit mappings can be incomplete. A bus still needs a proven
    // single-bit-change encoding to skip the default wide-bus check.
    for (auto& c : crossings_) {
        if (!isFlopChainSync(c.sync_type))
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01" && c.rule != "Ac_cdc03")
            continue;
        auto src_it = ff_by_path_.find(c.source_signal);
        if (src_it == ff_by_path_.end()) continue;
        if (src_it->second->width < 2) continue;
        // A Johnson counter or a gray-coded register changes one bit per
        // clock (detectJohnsonCounter, detectGrayCodePattern).
        if (src_it->second->twisted_ring || isGrayCounter(*src_it->second))
            continue;
        if (const auto slots = grayRingSize(*src_it->second)) {
            c.rationale += " Single-bit cycle after reset, gray_ring=" + std::to_string(slots) + ".";
            continue;
        }
        c.category = ViolationCategory::Caution;
        c.severity = Severity::Medium;
        c.id = "CAUTION-" + std::to_string(++caution_counter_);
        c.rule = "Ac_cdc04";
        c.recommendation = "[Ac_cdc04] Wide-bus crossing without gray code or "
            "handshake. Per-bit skew at the sync output may produce "
            "intermediate values. Consider gray coding the bus or gating "
            "with a single-bit handshake.";
    }
}

void SyncVerifier::enforceRequiredStages() {
    std::unordered_set<std::string> ids_in_use;
    for (const auto& crossing : crossings_)
        ids_in_use.insert(crossing.id);
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& crossing = crossings_[i];
        // An Ac_cdc12 record repeats a crossing as a review hint; the
        // crossing's own record carries the requirement.
        if (crossing.category == ViolationCategory::Waived || crossing.rule == "Ac_cdc12")
            continue;
        if (!missesRequiredStages(crossing)) {
            // Phase 1 deferred this id; a later phase (mux sync) dropped the
            // chain count, so it is an ordinary recognized synchronizer.
            if (crossing.category == ViolationCategory::Info && crossing.sync_type != SyncType::None &&
                !crossing.id.starts_with("INFO-"))
                crossing.id = "INFO-" + std::to_string(++info_counter_);
            continue;
        }
        crossing.category = ViolationCategory::Violation;
        crossing.severity = Severity::High;
        if (!crossing.id.starts_with("VIOLATION-")) {
            // Give back the detector's VIOLATION-n when a later phase
            // renumbered the crossing, so the report has no numbering gaps.
            const bool reuse = i < detector_ids_.size() && detector_ids_[i].starts_with("VIOLATION-") &&
                               !ids_in_use.contains(detector_ids_[i]);
            crossing.id = reuse ? detector_ids_[i] : "VIOLATION-" + std::to_string(++violation_counter_);
            ids_in_use.insert(crossing.id);
        }
        // A crossing that a phase already tagged with a more specific rule
        // (Ac_cdc02 comb-before-sync, Ac_cdc03 reconvergence, Ac_cdc04 wide
        // bus, ...) keeps it, so rule-keyed waivers and report consumers see
        // the same rule with or without --sync-stages; the shortfall is an
        // Ac_cdc01 finding stated in the recommendation. Later phases also
        // overwrite the recommendation with their own text ("Handshake
        // synchronizer detected."), so the reason for the VIOLATION goes
        // first and that hint follows it.
        if (crossing.rule.empty())
            crossing.rule = "Ac_cdc01";
        const std::string shortfall = "[Ac_cdc01] Synchronizer has " + std::to_string(*crossing.sync_stages) +
                                      " stages but " + std::to_string(required_stages_) +
                                      " are required (--sync-stages " + std::to_string(required_stages_) +
                                      "); add stages or relax the requirement.";
        if (crossing.recommendation.find(shortfall) == std::string::npos)
            crossing.recommendation =
                crossing.recommendation.empty() ? shortfall : shortfall + " " + crossing.recommendation;
    }
}

bool SyncVerifier::hasGrayForm(const FFNode& ff) const {
    if (ff.gray_counter.empty() || !ff.domain)
        return false;
    const auto it = ff_by_declared_path_.find(ff.gray_counter);
    const FFNode* counter = it == ff_by_declared_path_.end() ? nullptr : it->second;
    // Matching reset constants alone cannot prevent the encoder from
    // skipping counts when one flop remains in reset longer than the other.
    // The reset correspondence is the standard gray code of the counter's
    // reset -- or, for a proven non-standard encoding (gray_code_at_zero
    // set), exactly its code of 0 with the counter resetting to 0. A
    // custom encoding must not also pass through the standard reset:
    // ~(b ^ (b >> 1)) reset to 0 jumps two bits on the first update.
    const bool resetMatches =
        ff.reset_value && counter && counter->reset_value &&
        (ff.gray_code_at_zero ? (*counter->reset_value == 0 && *ff.reset_value == *ff.gray_code_at_zero)
                              : *ff.reset_value == (*counter->reset_value ^ (*counter->reset_value >> 1)));
    if (!counter || !resetMatches || !counter->unit_counter || !counter->domain ||
        !sameCaptureDomain(counter->domain, ff.domain))
        return false;
    auto resetPin = [&](const FFNode& node) -> SignalLevel {
        if (node.reset)
            return {node.reset->declared_path, node.reset->polarity == ResetSignal::Polarity::ActiveHigh};
        if (clock_db_ && clock_db_->declaredReset(node))
            return node.async_guard;
        return {};
    };
    auto sameReset = [&] {
        const auto a = resetPin(ff), b = resetPin(*counter);
        if (a.path.empty() || b.path.empty())
            return false;
        if (a.path == b.path)
            return a.high == b.high;
        const auto root = uniqueAliasRoot(a, reset_predecessors_, clock_db_, ambiguous_ff_paths_);
        return root && root == uniqueAliasRoot(b, reset_predecessors_, clock_db_, ambiguous_ff_paths_);
    };
    return sameReset() && ff.update_guard && ff.update_guard == counter->update_guard &&
           (ff.gray_next.empty() || ff.gray_next == counter->counter_next);
}

const SyncVerifier::SyncCellInstance* SyncVerifier::enclosingSyncCell(const CrossingReport& crossing) const {
    auto matches = [](const SgdcSyncCell::Filter& filter, const ClockDomain* domain) {
        if (filter.empty())
            return true;
        const auto* src = domain ? domain->source : nullptr;
        return src && src->declaration == ClockSource::Declaration::Sgdc &&
               (filter.clock.empty() || src->origin_signal == filter.clock) &&
               (filter.domain.empty() || src->sgdc_domain == filter.domain) &&
               (!filter.period || src->period_ns == filter.period);
    };
    const auto& signal = crossing.dest_signal;
    for (const auto& cell : sync_cell_instances_) {
        const auto& path = cell.path;
        if (signal != path && (!signal.starts_with(path) || signal[path.size()] != '.'))
            continue;
        if (!cell.rule ||
            (matches(cell.rule->from, crossing.source_domain) && matches(cell.rule->to, crossing.dest_domain)))
            return &cell;
    }
    return nullptr;
}

// ─── Advanced synchronizer pattern detection ───

/// Extract common prefix from a signal name, stripping numeric suffix/index.
/// e.g. "top.gray_ptr[2]" → "top.gray_ptr"
///      "top.gray_ptr_2"  → "top.gray_ptr_"
static std::string extractPrefix(const std::string& sig) {
    // Strip trailing [N]
    auto bracket = sig.rfind('[');
    if (bracket != std::string::npos && sig.back() == ']')
        return sig.substr(0, bracket);

    // Strip trailing digits
    auto pos = sig.size();
    while (pos > 0 && std::isdigit(static_cast<unsigned char>(sig[pos - 1])))
        --pos;
    if (pos < sig.size() && pos > 0)
        return sig.substr(0, pos);

    return sig;
}

void SyncVerifier::detectGrayCodePattern() {
    // The encoding, not a name, makes a gray code: the source flop loads the
    // binary-to-gray conversion of a unit-step counter (isGrayCounter). Its
    // bits change one at a time, so they may cross on separate synchronizers
    // without a reconvergence finding. A finding the encoding does not answer stands.
    // Group those synced crossings by (source_domain, dest_domain) pair
    // Key: source_domain_name + "|" + dest_domain_name
    std::unordered_map<std::string, std::vector<size_t>> domain_pair_crossings;

    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!c.source_domain || !c.dest_domain) continue;
        if (!isFlopChainSync(c.sync_type))
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01" && (extended_checks_ || c.rule != "Ac_cdc03"))
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal) || !isGrayCounter(*src->second))
            continue;

        std::string key = c.source_domain->canonical_name + "|" +
                          c.dest_domain->canonical_name;
        domain_pair_crossings[key].push_back(i);
    }

    for (auto& [key, indices] : domain_pair_crossings) {
        if (indices.size() < 3) continue;

        // Check if source signals share a common prefix with numeric suffix
        std::unordered_map<std::string, std::vector<size_t>> prefix_groups;
        for (auto idx : indices) {
            std::string prefix = extractPrefix(crossings_[idx].source_signal);
            prefix_groups[prefix].push_back(idx);
        }

        for (auto& [prefix, group_indices] : prefix_groups) {
            if (group_indices.size() < 3) continue;

            // Check if the leaf signal name matches FIFO pointer naming.
            // Use only the leaf portion (after last '.') to avoid false matches
            // from module names.
            bool is_fifo = false;
            std::string leaf_prefix = prefix;
            auto last_dot = leaf_prefix.rfind('.');
            if (last_dot != std::string::npos)
                leaf_prefix = leaf_prefix.substr(last_dot + 1);
            std::string lower_leaf = leaf_prefix;
            std::transform(lower_leaf.begin(), lower_leaf.end(),
                           lower_leaf.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            for (auto& pat : {"ptr", "addr", "wr_ptr", "rd_ptr",
                              "wptr", "rptr", "fifo"}) {
                if (lower_leaf.find(pat) != std::string::npos) {
                    is_fifo = true;
                    break;
                }
            }

            SyncType type = is_fifo ? SyncType::AsyncFIFO : SyncType::GrayCode;
            std::string rec = is_fifo
                ? "Async FIFO gray-coded pointer synchronizer detected."
                : "Gray code synchronizer detected.";

            for (auto idx : group_indices) {
                auto& c = crossings_[idx];
                c.sync_type = type;
                c.category = ViolationCategory::Info;
                c.severity = Severity::Info;
                c.rule = "Ac_cdc01";
                // As in Phase 1, a chain short of --sync-stages keeps its id for enforceRequiredStages.
                if (!missesRequiredStages(c) && !c.id.starts_with("INFO-"))
                    c.id = "INFO-" + std::to_string(++info_counter_);
                c.recommendation = rec;
            }
        }
    }
}

namespace {

// Hierarchical path helpers for FIFO structure recognition. Paths are
// dot-separated; generate-array entries keep their brackets in one
// component (gen_bit[0]).
std::string parentPath(const std::string& path) {
    const auto pos = path.rfind('.');
    return pos == std::string::npos ? std::string{} : path.substr(0, pos);
}

bool isUnderScope(const std::string& path, const std::string& scope) {
    return path.size() > scope.size() && path.starts_with(scope) && path[scope.size()] == '.';
}

} // namespace

bool SyncVerifier::isMemory(const FFNode& ff) {
    if (ff.addressed)
        return true;
    const auto scope = parentPath(ff.hier_path), outer = parentPath(scope);
    std::unordered_set<const FFNode*> pointers;
    for (const auto& c : crossings_) {
        const auto parent = parentPath(c.source_signal);
        if (parent.empty() || (parent != scope && parent != outer))
            continue;
        const auto it = ff_by_path_.find(c.source_signal);
        if (it == ff_by_path_.end() || it->second == &ff || pointers.contains(it->second))
            continue;
        const auto& source = *it->second;
        if (!source.twisted_ring && !isGrayCounter(source) && !grayRingSize(source))
            continue;
        if (std::ranges::any_of(pointers, [&](const FFNode* other) {
                return other->width == source.width && !sameCaptureDomain(other->domain, source.domain);
            }))
            return true;
        pointers.insert(&source);
    }
    return false;
}

void SyncVerifier::detectAsyncFifoStructures() {
    // An async FIFO's data path is unsynchronized by design: the memory
    // is written in the write domain and read combinationally in the
    // read domain, and safety comes from the gray pointers (empty/full)
    // synchronized in both directions. Without recognition every flop
    // that combinationally captures read data -- through a whole bus
    // fabric, in a SoC -- is an independent VIOLATION (top_earlgrey:
    // one storage source, 5,220 rows). Recognition therefore requires
    // the whole structure, not a name:
    //
    //   * one storage memory (unpacked array flop: storage_bits wider
    //     than one sampled word) in the write domain;
    //   * a gray pointer in the write domain crossing to the read
    //     domain on a counted flop chain of >= 2 stages, and a gray
    //     pointer in the read domain crossing back the same way;
    //   * both pointers the same width, direct children of one
    //     instance scope, the storage in that scope or one generate
    //     scope below it (prim_fifo_async's g_storage_mux.storage);
    //   * exactly one such storage and one pointer per direction in
    //     the scope -- ambiguity means no recognition.
    //
    // Both pointers require a proven encoding. Neither a pointer
    // name nor a conversion function's name proves how its bits change.
    //
    // This pass only annotates (fifo_structure). Storage crossings are
    // annotated only when the capturing domain is the read domain or a
    // proven same-edge gated branch: data captured in a third,
    // unrelated domain is not covered by the FIFO protocol.
    struct PointerCandidate {
        size_t crossing;
        const FFNode* source;
    };
    std::vector<PointerCandidate> pointers;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        const auto& c = crossings_[i];
        if (!isFlopChainSync(c.sync_type) || !c.sync_stages || *c.sync_stages < 2)
            continue;
        if (!c.source_domain || !c.dest_domain || sameCaptureDomain(c.source_domain, c.dest_domain))
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal))
            continue;
        if (src->second->width < 1 || (src->second->width > 1 && src->second->unit_counter))
            continue;
        const auto* edge = findEdge(c.source_signal, c.dest_signal);
        if (!edge || edge->control_only || edge->has_comb_logic || (edge->indexed_write && !edge->dest->proven_shift))
            continue;
        if (isGrayCounter(*src->second))
            pointers.push_back({i, src->second});
    }
    if (pointers.empty())
        return;

    // Storage candidates: unpacked-memory flops. storage_bits is the
    // flattened span; a plain wide register has storage_bits == 0 or
    // equal to its width. The span is missing when the memory is
    // written from a generate scope (prim_fifo_async's g_storage_mux),
    // so a runtime-indexed write into the flop is accepted as the same
    // evidence: a plain register is never written through a computed
    // address. A depth-1 memory (storage[0], toggle pointers) has
    // neither span nor indexed write; its unpacked-array depth is the
    // evidence a plain register of the same width does not have.
    // An array that moves its entries on, such as a synchronizer, is none.
    std::unordered_set<const FFNode*> indexedWriteDests;
    for (const auto& edge : edges_)
        if (edge.indexed_write && edge.dest)
            indexedWriteDests.insert(edge.dest);
    std::vector<const FFNode*> storages;
    for (const auto& ff : ff_nodes_) {
        if (ff->domain && ff->width >= 1 && !ff->self_shift && !ambiguous_ff_paths_.contains(ff->hier_path) &&
            (ff->storage_bits > ff->width || ff->storage_depth == 1 || indexedWriteDests.contains(ff.get())))
            storages.push_back(ff.get());
    }
    if (storages.empty())
        return;

    for (const auto* storage : storages) {
        // Candidate scopes, tightest first: the storage's parent, then
        // its grandparent (one generate scope of slack). The first
        // scope that yields a unique pointer pair wins; a scope with
        // another storage in it is ambiguous and stops the search.
        const std::string scopes[] = {parentPath(storage->hier_path), parentPath(parentPath(storage->hier_path))};
        for (const std::string& scope : scopes) {
            if (scope.empty())
                continue;
            bool ambiguousStorage = false;
            for (const auto* other : storages) {
                if (other != storage && isUnderScope(other->hier_path, scope) &&
                        parentPath(other->hier_path) == scope ||
                    (other != storage && isUnderScope(other->hier_path, scope) &&
                     parentPath(parentPath(other->hier_path)) == scope))
                    ambiguousStorage = true;
            }
            if (ambiguousStorage)
                break;
            const PointerCandidate* writePtr = nullptr;
            const PointerCandidate* readPtr = nullptr;
            bool ambiguous = false;
            for (const auto& candidate : pointers) {
                // Pointers are direct children of the FIFO instance.
                if (parentPath(candidate.source->hier_path) != scope)
                    continue;
                const auto& c = crossings_[candidate.crossing];
                if (sameCaptureDomain(c.source_domain, storage->domain)) {
                    if (writePtr && writePtr->source != candidate.source)
                        ambiguous = true;
                    writePtr = &candidate;
                } else if (sameCaptureDomain(c.dest_domain, storage->domain)) {
                    if (readPtr && readPtr->source != candidate.source)
                        ambiguous = true;
                    readPtr = &candidate;
                }
            }
            if (ambiguous)
                break;
            if (!writePtr || !readPtr)
                continue;
            const auto& writeCrossing = crossings_[writePtr->crossing];
            const auto& readCrossing = crossings_[readPtr->crossing];
            // The two directions must connect the same pair of domains
            // at the same pointer width.
            if (!sameCaptureDomain(writeCrossing.dest_domain, readCrossing.source_domain) ||
                writePtr->source->width != readPtr->source->width)
                break;
            const ClockDomain* readDomain = readCrossing.source_domain;
            crossings_[writePtr->crossing].fifo_structure = FifoStructure{scope, "write_pointer", true};
            crossings_[readPtr->crossing].fifo_structure = FifoStructure{scope, "read_pointer", true};
            for (auto& c : crossings_) {
                if (c.source_signal != storage->hier_path || c.fifo_structure)
                    continue;
                if (!c.dest_domain || sameCaptureDomain(c.dest_domain, storage->domain))
                    continue;
                // A shared physical root can include dividers and opposite edges.
                const auto dest = ff_by_path_.find(c.dest_signal);
                if (sameCaptureDomain(c.dest_domain, readDomain) ||
                    (clock_db_ && dest != ff_by_path_.end() && !ambiguous_ff_paths_.contains(c.dest_signal) &&
                     clock_db_->sameFifoReadClock(*readPtr->source, *dest->second)))
                    c.fifo_structure = FifoStructure{scope, "storage", true};
            }
            break;
        }
    }
}

void SyncVerifier::propagateAsyncFifoStorage() {
    // Match the memory address to the binary counter behind this instance's
    // proven write pointer before comparing write enables.
    std::unordered_map<std::string, const FFNode*> counters, write_pointers, read_pointers;
    std::unordered_map<std::string, std::optional<bool>> written_when_full;
    for (const auto& c : crossings_) {
        if (!c.fifo_structure || !c.fifo_structure->gray_proven)
            continue;
        const bool writes = c.fifo_structure->role == "write_pointer";
        const auto ptr = ff_by_path_.find(c.source_signal);
        if (ptr == ff_by_path_.end() || (!writes && c.fifo_structure->role != "read_pointer"))
            continue;
        (writes ? write_pointers : read_pointers)[c.fifo_structure->instance_path] = ptr->second;
        if (!writes)
            continue;
        const auto counter = ff_by_declared_path_.find(ptr->second->gray_counter);
        if (counter != ff_by_declared_path_.end())
            counters[c.fifo_structure->instance_path] = counter->second;
    }
    // A proven pointer pair covers only the storage data path in the
    // read domain. Other findings and unproven annotations stay intact.
    for (auto& c : crossings_) {
        if (!c.fifo_structure || !c.fifo_structure->gray_proven || c.fifo_structure->role != "storage")
            continue;
        if (c.category != ViolationCategory::Violation || c.rule != "Ac_cdc01" || c.sync_type != SyncType::None ||
            c.relationship != "asynchronous")
            continue;
        c.sync_type = SyncType::AsyncFIFO;
        const auto counter = counters.find(c.fifo_structure->instance_path);
        const auto storage = ff_by_path_.find(c.source_signal);
        bool guarded = false; // the RTL itself says that every write advances the pointer
        if (counter != counters.end() && storage != ff_by_path_.end() && !storage->second->storage_index.empty() &&
            storage->second->storage_index == counter->second->declared_path) {
            const auto& store = storage->second->write_enable;
            const auto& advance = counter->second->write_enable;
            auto isIn = [](const auto& all) {
                return [&](const auto& term) { return std::ranges::find(all, term) != all.end(); };
            };
            guarded = !advance.empty() && std::ranges::all_of(advance, isIn(store));
            if (!guarded && !store.empty() && std::ranges::all_of(store, isIn(advance))) {
                c.category = ViolationCategory::Caution;
                c.severity = Severity::Medium;
                c.rule = "Ac_cdc13";
                c.id = "CAUTION-" + std::to_string(++caution_counter_);
                c.rationale = "FIFO storage uses a strict subset of the write pointer enable terms. "
                              "The pointer can stall while the memory write remains enabled.";
                c.recommendation = "Check for overwrite while full. Verify that storage writes and pointer "
                                   "advances accept the same requests. Additional pointer conditions:";
                for (const auto& term : advance)
                    if (std::ranges::find(store, term) == store.end())
                        c.recommendation += (term.high ? " " : " !") + term.path;
                continue;
            }
        }
        const auto write = write_pointers.find(c.fifo_structure->instance_path);
        const auto read = read_pointers.find(c.fifo_structure->instance_path);
        const auto [known, added] = written_when_full.try_emplace(c.fifo_structure->instance_path);
        if (added && write != write_pointers.end() && read != read_pointers.end() && storage != ff_by_path_.end())
            known->second = writesWhenFull(*write->second, *storage->second, *read->second);
        if (known->second.value_or(false)) {
            c.category = ViolationCategory::Caution;
            c.severity = Severity::Medium;
            c.rule = "Ac_cdc13";
            c.id = "CAUTION-" + std::to_string(++caution_counter_);
            c.rationale = "The storage can be written while the write pointer waits for the read side.";
            c.recommendation = "Check for overwrite while full. Write the storage under the condition that advances "
                               "the pointer. Without it, the FIFO must always leave the entry at the write address "
                               "free.";
            continue;
        }
        c.category = ViolationCategory::Info;
        c.severity = Severity::Info;
        c.id = "INFO-" + std::to_string(++info_counter_);
        c.recommendation = "Async FIFO data path recognized at " + c.fifo_structure->instance_path +
                           ": storage read data captured in the read domain. Verify the empty/full "
                           "protocol and reset sequencing; they are not checked structurally.";
        if (!known->second && !guarded)
            c.recommendation += " Whether the storage can be written while the FIFO is full could not be determined; "
                                "check that, too.";
        c.rationale = "The FIFO has structurally proven Gray pointers synchronized in both directions. "
                      "The storage data is captured in the read domain or a proven same-edge gated branch. "
                      "Capture gated by synchronized empty/full flags is assumed, not verified.";
    }
}

void SyncVerifier::propagateReqAckControl() {
    // The destination side of prim_sync_reqack (dst_fsm_cs, dst_ack_q)
    // is clocked by the destination domain and, by the primitive's
    // contract, only ever sees the internally synchronized request
    // (dst_req via req_sync) and dst_ack_i, which the caller asserts
    // only while that synchronized request is active. When the
    // caller's ack combinationally reads data held stable for the
    // handshake (spi_host_command_cdc: core_ready reads the held
    // command word, ack = (ready | sw_rst) & synchronized req), the
    // fan-in cone of dst_fsm_cs/dst_ack_q reaches every launch-domain
    // register behind the held word. Counting each as an independent
    // unsynchronized crossing double-counts the handshake: the req/ack
    // pair itself is already the reported crossing. This is the same
    // protocol assumption detectSyncedEnableCapture makes for data
    // captured under a synchronized enable, narrowed to the primitive
    // whose structure proves the synchronized request exists.
    //
    // Narrow conditions, all required: the instance's own req crossing
    // (src_req_q into req_sync) and ack crossing (dst_ack_q into
    // ack_sync) are both recognized handshakes, so a module merely
    // named prim_sync_reqack without synchronizers inside proves
    // nothing; the traced source is outside the primitive and in the
    // request's launch domain, the only domain whose data the protocol
    // holds (a third domain's control stays a VIOLATION); and only the
    // plain asynchronous Ac_cdc01 VIOLATION is downgraded, as in
    // propagateAsyncFifoStorage. Whether the caller really holds the
    // data and asserts ack only under the synchronized request is a
    // protocol contract this structural check cannot verify; the
    // rationale says so instead of claiming safety.
    struct ReqAckInstance {
        const CrossingReport* req = nullptr;
        const CrossingReport* ack = nullptr;
    };
    std::unordered_map<std::string, ReqAckInstance> instances;
    auto leafOf = [](const std::string& path) {
        const auto dot = path.rfind('.');
        return dot == std::string::npos ? path : path.substr(dot + 1);
    };
    auto prefixOf = [](const std::string& path) {
        const auto dot = path.rfind('.');
        return dot == std::string::npos ? std::string{} : path.substr(0, dot);
    };
    for (const auto& c : crossings_) {
        if (c.sync_type != SyncType::Handshake || !c.source_domain || !c.dest_domain)
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal) ||
            src->second->primitive_name != "prim_sync_reqack" || src->second->width != 1)
            continue;
        const std::string prefix = prefixOf(c.source_signal);
        if (prefix.empty())
            continue;
        if (leafOf(c.source_signal) == "src_req_q" && c.dest_signal.starts_with(prefix + ".req_sync."))
            instances[prefix].req = &c;
        else if (leafOf(c.source_signal) == "dst_ack_q" && c.dest_signal.starts_with(prefix + ".ack_sync."))
            instances[prefix].ack = &c;
    }

    for (auto& c : crossings_) {
        if (c.category != ViolationCategory::Violation || c.rule != "Ac_cdc01" || c.sync_type != SyncType::None ||
            c.relationship != "asynchronous" || !c.source_domain || !c.dest_domain)
            continue;
        const auto dest = ff_by_path_.find(c.dest_signal);
        if (dest == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.dest_signal) ||
            dest->second->primitive_name != "prim_sync_reqack" || dest->second->width != 1)
            continue;
        const std::string leaf = leafOf(c.dest_signal);
        if (leaf != "dst_fsm_cs" && leaf != "dst_ack_q")
            continue;
        const std::string prefix = prefixOf(c.dest_signal);
        const auto instance = instances.find(prefix);
        if (instance == instances.end() || !instance->second.req || !instance->second.ack)
            continue;
        const CrossingReport& req = *instance->second.req;
        const CrossingReport& ack = *instance->second.ack;
        // The ack must mirror the req (dst -> src); detectHandshakePattern
        // already pairs them that way, but do not rely on it here.
        if (!sameCaptureDomain(ack.source_domain, req.dest_domain) ||
            !sameCaptureDomain(ack.dest_domain, req.source_domain))
            continue;
        // Only the request launch domain's held data/control is answered
        // by the protocol, and only from outside the primitive: an
        // internal source reaching dst_fsm_cs directly would bypass
        // req_sync, which is exactly the bug this must not hide.
        if (c.source_signal.starts_with(prefix + ".") || !sameCaptureDomain(c.source_domain, req.source_domain) ||
            !sameCaptureDomain(c.dest_domain, req.dest_domain))
            continue;
        c.category = ViolationCategory::Info;
        c.severity = Severity::Info;
        c.sync_type = SyncType::Handshake;
        c.sync_stages.reset();
        c.id = "INFO-" + std::to_string(++info_counter_);
        c.recommendation = "Req/ack handshake control path recognized at " + prefix +
                           ": destination FSM/ack capture under the synchronized request. Verify the caller "
                           "holds launch-domain data stable and asserts ack only while the synchronized "
                           "request is active; that contract is not checked structurally.";
        c.rationale = "Destination is " + leaf +
                      " inside a prim_sync_reqack instance whose req and ack crossings are both "
                      "recognized handshakes, so its capture condition is the internally synchronized "
                      "request and the caller's ack, not the traced launch-domain source directly. "
                      "The source is held-data/control of the handshake protocol rather than an "
                      "independent unsynchronized crossing; the hold/ack contract is assumed, not "
                      "verified.";
    }
}

void SyncVerifier::recognizeLcMultirailSync() {
    // OpenTitan life-cycle control signals are multirail encoded
    // (lc_tx_t: On = 4'b1010, Off = 4'b0101). prim_lc_sender registers
    // the encoding in a hand-picked prim_flop so synthesis cannot
    // collapse the rails, and each receiver captures it in prim_lc_sync,
    // a prim_flop_2sync whose output the receiver decodes by equality
    // against On. Phase 3b flags that capture Ac_cdc04 because a plain
    // wide bus through per-bit synchronizers can resolve incoherently;
    // here incoherence is the design: skew between rails can only
    // produce transient values that are neither On nor Off, and the
    // equality decode reads those as disabled, never as a spurious On.
    //
    // Narrow conditions, all required: the plain asynchronous Ac_cdc04
    // CAUTION on a counted flop chain (the only verdict this structure
    // answers; a VIOLATION means no synchronizer captured the signal at
    // all, which the encoding does not excuse), the source flop is the
    // prim_flop inside a prim_lc_sender, the capture flop is the
    // prim_flop inside prim_flop_2sync inside a prim_lc_sync, and both
    // are the same multirail width -- so a module merely named
    // prim_lc_sender/prim_lc_sync without that internal structure, or a
    // resized capture, proves nothing. The encoding values themselves,
    // the sender being quasi-static, and the receiver actually decoding
    // fail-safe are protocol contracts this structural check cannot
    // verify; the rationale says so instead of claiming safety.
    // sync_stages is kept so enforceRequiredStages still gates a chain
    // shorter than --sync-stages.
    auto inside = [](const FFNode& ff, std::initializer_list<const char*> chain) {
        if (ff.primitive_name != "prim_flop" || ff.ancestor_primitives.size() < chain.size())
            return false;
        size_t i = 0;
        for (const char* name : chain) {
            if (ff.ancestor_primitives[i++] != name)
                return false;
        }
        return true;
    };
    for (auto& c : crossings_) {
        if (c.category != ViolationCategory::Caution || c.rule != "Ac_cdc04" || !isFlopChainSync(c.sync_type) ||
            c.relationship != "asynchronous" || !c.sync_stages || *c.sync_stages < 2)
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        const auto dst = ff_by_path_.find(c.dest_signal);
        if (src == ff_by_path_.end() || dst == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal) ||
            ambiguous_ff_paths_.contains(c.dest_signal))
            continue;
        if (src->second->width < 2 || dst->second->width != src->second->width ||
            !inside(*src->second, {"prim_lc_sender"}) || !inside(*dst->second, {"prim_flop_2sync", "prim_lc_sync"}))
            continue;
        const auto* edge = findEdge(c.source_signal, c.dest_signal);
        if (!edge || edge->control_only || edge->indexed_write)
            continue;
        c.category = ViolationCategory::Info;
        c.severity = Severity::Info;
        c.sync_type = SyncType::Multirail;
        c.rule = "Ac_cdc01";
        c.id = "INFO-" + std::to_string(++info_counter_);
        c.recommendation = "Life-cycle multirail synchronizer recognized: prim_lc_sender encoding captured by "
                           "prim_lc_sync. Verify the On/Off encoding, that the sender is quasi-static, and that "
                           "the receiver decode treats every non-On value as disabled; those contracts are not "
                           "checked structurally.";
        c.rationale = "Source is the prim_flop inside a prim_lc_sender and the capture flop is the "
                      "prim_flop inside prim_flop_2sync inside a prim_lc_sync at the same multirail width, "
                      "so this is the recognized life-cycle multirail transfer rather than a plain wide bus: "
                      "per-bit skew at the synchronizer output can only produce transient values that are "
                      "neither the On nor the Off encoding. The encoding values, quasi-static sender and "
                      "fail-safe receiver decode are assumed, not verified.";
    }
}

void SyncVerifier::recognizeAlertDiffPairSync() {
    // OpenTitan alert signals are differentially encoded pairs
    // (alert_p/n, ping_p/n, ack_p/n): the sender registers the pair in
    // a hand-picked 2-bit prim_generic_flop (idle 2'b10, active 2'b01)
    // so synthesis cannot collapse it, and the receiver captures each
    // leg in its own prim_flop_2sync inside prim_diff_decode. Phase 3
    // flags each leg Ac_cdc04 because a plain 2-bit bus through split
    // synchronizers can resolve incoherently; here incoherence is the
    // design: both legs flip together, prim_diff_decode's skew FSM
    // tolerates them being sampled one cycle apart, and only a
    // persistent inconsistent pair raises sigint. This is the same
    // shape as the life-cycle multirail transfer (Phase 12d), with a
    // skew-tolerant decoder instead of an equality decode.
    //
    // Narrow conditions, all required: the plain asynchronous Ac_cdc04
    // CAUTION on a counted flop chain (the only verdict this structure
    // answers; a VIOLATION means no synchronizer captured the leg at
    // all, which the encoding does not excuse), the source flop is the
    // 2-bit prim_generic_flop inside a prim_alert_sender or
    // prim_alert_receiver, the capture flop is the 1-bit prim_flop
    // inside prim_flop_2sync inside prim_diff_decode inside the
    // opposite primitive, the edge carries exactly one source bit with
    // no combinational logic in front of the leg, and the sibling leg
    // (the other source bit) is captured by the same prim_diff_decode
    // instance -- so a module merely named prim_alert_sender without
    // the internal prim_generic_flop, a plain split capture, or a
    // single leg reaching the decoder proves nothing. The encoding
    // values, the leg skew staying below the shortest clock period
    // (the prim_alert_sender integration requirement), and the
    // four-phase handshake protocol are contracts this structural
    // check cannot verify; the rationale says so instead of claiming
    // safety. sync_stages is kept so enforceRequiredStages still
    // gates a chain shorter than --sync-stages.
    struct Candidate {
        size_t index;
        int leg;             // source bit captured by this leg
        std::string decoder; // prim_diff_decode instance scope
    };
    std::vector<Candidate> candidates;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        const auto& c = crossings_[i];
        if (c.category != ViolationCategory::Caution || c.rule != "Ac_cdc04" || !isFlopChainSync(c.sync_type) ||
            c.relationship != "asynchronous" || !c.sync_stages || *c.sync_stages < 2)
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        const auto dst = ff_by_path_.find(c.dest_signal);
        if (src == ff_by_path_.end() || dst == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal) ||
            ambiguous_ff_paths_.contains(c.dest_signal))
            continue;
        const FFNode& source = *src->second;
        const FFNode& dest = *dst->second;
        if (source.primitive_name != "prim_generic_flop" || source.width != 2 || source.ancestor_primitives.empty() ||
            (source.ancestor_primitives[0] != "prim_alert_sender" &&
             source.ancestor_primitives[0] != "prim_alert_receiver"))
            continue;
        const std::string opposite =
            source.ancestor_primitives[0] == "prim_alert_sender" ? "prim_alert_receiver" : "prim_alert_sender";
        if (dest.primitive_name != "prim_flop" || dest.width != 1 || dest.ancestor_primitives.size() < 3 ||
            dest.ancestor_primitives[0] != "prim_flop_2sync" || dest.ancestor_primitives[1] != "prim_diff_decode" ||
            dest.ancestor_primitives[2] != opposite)
            continue;
        const auto* edge = findEdge(c.source_signal, c.dest_signal);
        if (!edge || edge->control_only || edge->indexed_write || edge->has_comb_logic || edge->bit_routes.size() != 1)
            continue;
        const auto& route = edge->bit_routes.front();
        if (route.control || route.src_hi - route.src_lo != 1 || route.dst_lo != 0 || route.dst_hi != 1)
            continue;
        // The decoder instance scope: dest is
        // <decoder>.gen_async.i_sync_p.u_sync_1.q_o, so strip the leaf,
        // the stage instance and the leg synchronizer instance. The
        // sibling leg must land in the same scope.
        std::string decoder = c.dest_signal;
        for (int strip = 0; strip < 3; ++strip) {
            const auto pos = decoder.rfind('.');
            if (pos == std::string::npos) {
                decoder.clear();
                break;
            }
            decoder.erase(pos);
        }
        if (decoder.empty())
            continue;
        candidates.push_back({i, route.src_lo, decoder});
    }
    for (const auto& candidate : candidates) {
        const bool paired = std::ranges::any_of(candidates, [&](const Candidate& other) {
            return other.index != candidate.index && other.leg != candidate.leg && other.decoder == candidate.decoder &&
                   crossings_[other.index].source_signal == crossings_[candidate.index].source_signal &&
                   crossings_[other.index].dest_signal != crossings_[candidate.index].dest_signal;
        });
        if (!paired)
            continue;
        auto& c = crossings_[candidate.index];
        c.category = ViolationCategory::Info;
        c.severity = Severity::Info;
        c.sync_type = SyncType::DiffPair;
        c.rule = "Ac_cdc01";
        c.id = "INFO-" + std::to_string(++info_counter_);
        c.recommendation = "Alert differential-pair synchronizer recognized: prim_alert_sender/receiver pair "
                           "captured by prim_diff_decode. Verify the differential encoding, that the leg skew "
                           "stays below the shortest clock period, and the handshake protocol; those contracts "
                           "are not checked structurally.";
        c.rationale = "Source is one leg of the 2-bit prim_generic_flop inside a prim_alert_sender or "
                      "prim_alert_receiver and the capture flop is the prim_flop inside prim_flop_2sync "
                      "inside prim_diff_decode inside the opposite primitive, with the sibling leg captured "
                      "by the same decoder instance, so this is the recognized alert differential transfer "
                      "rather than a plain wide bus: both legs flip together and the decoder's skew FSM "
                      "tolerates them resolving one cycle apart, raising sigint only on a persistent "
                      "inconsistent pair. The encoding values, leg skew bound and handshake protocol are "
                      "assumed, not verified.";
    }
}

void SyncVerifier::detectHandshakePattern() {
    // Pair individual signals: an acknowledgement must depend on a
    // synchronized request and cross back to its original clock.
    std::unordered_map<const FFNode*, std::vector<CrossingReport*>> replies;
    std::vector<CrossingReport*> requests;
    for (auto& c : crossings_) {
        if (!isFlopChainSync(c.sync_type) || !c.source_domain || !c.dest_domain)
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || src->second->width != 1)
            continue;
        std::string leaf = "_" + c.source_signal.substr(c.source_signal.rfind('.') + 1) + "_";
        std::transform(leaf.begin(), leaf.end(), leaf.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (leaf.find("_ack_") != std::string::npos || leaf.find("_acknowledge_") != std::string::npos)
            replies[src->second].push_back(&c);
        if (leaf.find("_req_") != std::string::npos || leaf.find("_request_") != std::string::npos)
            requests.push_back(&c);
    }
    for (auto* req : requests) {
        auto pairWith = [&](const FFNode* response) {
            const auto acks = replies.find(response);
            if (acks == replies.end())
                return;
            for (auto* ack : acks->second) {
                if (ack->dest_domain != req->source_domain || ack->source_domain != req->dest_domain)
                    continue;
                for (auto* crossing : {req, ack}) {
                    crossing->sync_type = SyncType::Handshake;
                    crossing->recommendation = "Handshake synchronizer detected.";
                }
            }
        };
        // This primitive exposes the response logic to the caller. Pair
        // only its own registered endpoints, preserving its SVA contract.
        const auto* source = ff_by_path_.at(req->source_signal);
        if (source->primitive_name == "prim_sync_reqack" && source->hier_path.ends_with(".src_req_q")) {
            const auto prefix = source->hier_path.substr(0, source->hier_path.rfind('.'));
            if (const auto ack = ff_by_path_.find(prefix + ".dst_ack_q"); ack != ff_by_path_.end())
                pairWith(ack->second);
        }
        auto* stage = ff_by_path_.at(req->dest_signal);
        for (int depth = 2; depth <= req->sync_stages.value_or(0); ++depth) {
            stage = findNextFF(stage, depth == 2 ? findEdge(req->source_signal, req->dest_signal) : nullptr);
            const auto fanout = edges_from_.find(stage);
            if (fanout == edges_from_.end())
                break;
            for (const auto* edge : fanout->second)
                pairWith(edge->dest);
        }
    }
}

void SyncVerifier::detectPulseSyncPattern() {
    // An XOR of adjacent settled samples can expose both transitions of
    // a level. A short event can disappear before either sample sees it.
    auto hasEdgeDetector = [&](const FFNode* tap, const FFNode* delayed) {
        const auto a = outputs_.find(tap);
        const auto b = outputs_.find(delayed);
        if (a != outputs_.end() && b != outputs_.end()) {
            for (const auto* left : a->second) {
                if (left->operation != "^" || left->bits.control)
                    continue;
                for (const auto* right : b->second) {
                    if (right->operation == "^" && !right->bits.control && right->port == left->port &&
                        left->bits.dst_lo == right->bits.dst_lo && left->bits.dst_hi == right->bits.dst_hi)
                        return true;
                }
            }
        }
        if (const auto it = edges_from_.find(tap); it != edges_from_.end()) {
            for (const auto* edge : it->second) {
                if (!edge->dest || edge->dest->domain != tap->domain || edge->dest->width != 1 || edge->control_only ||
                    edge->operation != "^")
                    continue;
                const auto* other = findEdge(delayed->hier_path, edge->dest->hier_path);
                if (other && !other->control_only && other->operation == "^")
                    return true;
            }
        }
        return false;
    };
    for (auto& crossing : crossings_) {
        if (!isFlopChainSync(crossing.sync_type))
            continue;

        // Find the dest FF (first sync stage) via hash index
        auto ff_it = ff_by_path_.find(crossing.dest_signal);
        if (ff_it == ff_by_path_.end()) continue;
        const FFNode* dest_ff = ff_it->second;

        const auto* launch = findEdge(crossing.source_signal, crossing.dest_signal);
        const FFNode* second = findNextFF(dest_ff, launch);
        if (!second)
            continue;

        // The observed tap terminates the counted chain. Its delay
        // register is functional logic, not another synchronizer stage.
        const auto* tap = second;
        for (int i = 2; tap && i < crossing.sync_stages.value_or(2); ++i)
            tap = findNextFF(tap);
        const auto readers = edges_from_.find(tap);
        if (launch && crossing.category == ViolationCategory::Info && crossing.relationship == "asynchronous" &&
            launch->source->samples_input && launch->source->plain_capture && launch->source->width == 1 &&
            dest_ff->width == 1 && second->width == 1 && readers != edges_from_.end() &&
            std::ranges::any_of(readers->second, [&](const FFEdge* edge) {
                return isNextStage(*edge) && edge->dest->width == 1 && edge->dest->plain_capture &&
                       hasEdgeDetector(tap, edge->dest);
            })) {
            crossing.category = ViolationCategory::Caution;
            crossing.id = "CAUTION-" + std::to_string(++caution_counter_);
            crossing.severity = Severity::Medium;
            crossing.rule = "Ac_cdc14";
            crossing.rationale += " An XOR combines the synchronized level with its delayed copy. "
                                  "The launch register copies a level without a proven event toggle.";
            crossing.recommendation = "[Ac_cdc14] Verify input hold time and whether both edges are intended. "
                                      "For short pulses use an event toggle with adequate spacing or a handshake.";
            continue;
        }

        // A registered edge detector must use two different chain
        // stages. Older graph producers may omit the operator.
        std::unordered_set<const FFNode*> chain_ffs{dest_ff, second};
        // Bounded BFS forward extension: any same-domain FF
        // reachable from a chain FF via a no-comb single-source
        // edge is part of the delay path. Walks up to MAX_DEPTH
        // hops (covers `s1->s2->s3->s4->s4_d` plus extra delay taps
        // that real designs add for deeper XOR debouncing).
        //
        // MAX_DEPTH=6 is chosen because Cummings (SNUG 2008,
        // "Clock Domain Crossing (CDC) Design & Verification
        // Techniques Using SystemVerilog") describes pulse
        // synchronizers using at most 3-stage sync chains with
        // 1-2 additional delay taps for the XOR edge detector --
        // 6 hops covers the deepest practical configuration. The
        // bound also prevents pathological explosion on dense
        // graphs. (Round 10 US-803.)
        constexpr size_t MAX_DEPTH = 6;
        std::vector<const FFNode*> frontier{second};
        for (size_t depth = 0; depth < MAX_DEPTH && !frontier.empty(); ++depth) {
            std::vector<const FFNode*> next_frontier;
            for (auto* node : frontier) {
                auto fe_it = edges_from_.find(node);
                if (fe_it == edges_from_.end()) continue;
                for (auto* fwd_edge : fe_it->second) {
                    if (!fwd_edge->dest) continue;
                    if (fwd_edge->dest->domain != second->domain)
                        continue;
                    if (fwd_edge->control_only || fwd_edge->has_comb_logic)
                        continue;
                    if (!isSingleSourceFF(fwd_edge->dest)) continue;
                    if (chain_ffs.insert(fwd_edge->dest).second)
                        next_frontier.push_back(fwd_edge->dest);
                }
            }
            frontier = std::move(next_frontier);
        }

        // The XOR consumer: a same-domain FF that two chain FFs feed
        // directly. For deep chains the taps live multiple hops
        // downstream (`s4`/`s4_d`).
        std::unordered_map<const FFNode*, const FFNode*> first_tap;
        const bool pulse = std::ranges::any_of(chain_ffs, [&](const FFNode* chain_ff) {
            const auto uses = edges_from_.find(chain_ff);
            return uses != edges_from_.end() && std::ranges::any_of(uses->second, [&](const FFEdge* edge) {
                       return edge->dest && !edge->control_only && edge->dest->domain == second->domain &&
                              edge->dest->fanin_signals.size() >= 2 &&
                              (edge->operation.empty() || edge->operation == "^" || edge->operation == "~^" ||
                               edge->operation == "!=") &&
                              first_tap.try_emplace(edge->dest, chain_ff).first->second != chain_ff;
                   });
        });
        if (pulse) {
            crossing.sync_type = SyncType::PulseSync;
            crossing.recommendation = "Pulse synchronizer detected.";
        }
    }
}

// Give the unaffected lanes an enable witness only for one exact payload
// transfer and one isolated scalar synchronizer. All shared bits stay unsafe.
void SyncVerifier::reviewEnableOverlap(CrossingReport& row, const FFEdge& data, const FFEdge& qualifier) const {
    const auto* first = qualifier.dest;
    const auto fanout = edges_from_.find(first);
    if (data.source->storage_depth || data.dest->storage_depth || data.dest->samples_input ||
        data.bit_mapping_missing || data.indexed_write || data.has_comb_logic || data.bit_routes.size() != 1 ||
        qualifier.bit_mapping_missing || qualifier.indexed_write || qualifier.bit_routes.empty() || first->width != 1 ||
        !first->nonblocking_copy || outputs_.contains(first) || first->drives_event_or_primitive ||
        ambiguous_ff_paths_.contains(first->hier_path) || ambiguous_ff_paths_.contains(data.source->hier_path) ||
        fanout == edges_from_.end() || fanout->second.size() != 1)
        return;
    const auto* next = fanout->second.front();
    const auto* stage = next->dest;
    if (!stage || stage->copied_from != first || stage->declared_path != data.dest->load_gates.front().front().signal ||
        next->bit_mapping_missing || ambiguous_ff_paths_.contains(stage->hier_path))
        return;
    const auto& d = data.bit_routes.front();
    if (!d.positional || d.control || d.dst_lo != 0 || d.dst_hi != data.dest->width || d.src_hi - d.src_lo != d.dst_hi)
        return;
    // A reduction into a single-bit enable need not be positional. Its
    // entire source interval can affect the enable, including all aliases.
    std::vector<std::pair<int, int>> affected;
    for (const auto& q : qualifier.bit_routes) {
        if (q.control || q.dst_lo != 0 || q.dst_hi != 1 || q.src_lo >= q.src_hi || q.src_lo < d.src_lo ||
            q.src_hi > d.src_hi)
            return;
        affected.emplace_back(q.src_lo, q.src_hi);
    }
    std::ranges::sort(affected);
    size_t count = 0;
    for (auto [lo, hi] : affected) {
        if (count && lo <= affected[count - 1].second)
            affected[count - 1].second = std::max(affected[count - 1].second, hi);
        else
            affected[count++] = {lo, hi};
    }
    if (count == 1 && affected.front() == std::pair{d.src_lo, d.src_hi})
        return;
    auto add = [&](int lo, int hi, bool unsafe) {
        if (lo < hi)
            row.lane_evidence.push_back(
                {lo, lo - d.src_lo, hi - lo, unsafe ? "unsafe" : "enable", unsafe ? "" : stage->hier_path});
    };
    int cursor = d.src_lo;
    for (size_t i = 0; i < count; ++i) {
        const auto [lo, hi] = affected[i];
        add(cursor, lo, false);
        add(lo, hi, true);
        cursor = hi;
    }
    add(cursor, d.src_hi, false);
}

void SyncVerifier::detectSyncedEnableCapture() {
    overlapping_enables_.clear();
    // An unsynchronized data crossing whose destination loads only while a
    // stage of a recognized synchronizer chain at least --sync-stages deep
    // (never the first), carrying a signal from the data's own source domain
    // into the destination domain, is true (FFNode::load_gates), or on an
    // edge of it (`s != t`, t the stage after s), is a MUX synchronizer: the
    // protocol holds the data while the enable crosses, and the enable's own
    // crossing carries the stage requirement. Every other signal the load
    // conditions read must be a settled flop of the destination domain (the
    // destination's own asynchronous reset aside): one from another domain,
    // a crossing's capture flop or a stage before --sync-stages (which may
    // be metastable), or a net or port svlens cannot place, may load some
    // bits and not others. Anything else leaves the VIOLATION.
    // A bit of a shift register is such a stage too, as `s[1]` of
    // `s <= {s[0], req}` is.

    // Keep the receiving clocks as well as the launch clock. A pairwise
    // exception may separate the data receiver from an earlier enable stage.
    struct EnableChain {
        const ClockDomain* source;
        const FFNode* first;
        std::vector<const ClockDomain*> receivers;
    };
    // The flops that hold nothing but the request, however deep they are (see `unsettled`).
    std::unordered_map<const FFNode*, EnableChain> synced_stage_source;
    // The depth of the first stage of each flop that is not behind enough of them.
    std::unordered_map<const FFNode*, int> unsettled;
    auto addUnsettled = [&](const FFNode* ff, int depth) {
        const auto [it, inserted] = unsettled.try_emplace(ff, depth);
        const bool nearer = inserted || depth < it->second;
        if (nearer)
            it->second = depth;
        return nearer;
    };
    // The shift registers that a signal of another clock controls. Each stage
    // of them can be unstable.
    std::unordered_set<const FFNode*> exposed;
    for (const auto& edge : edges_) {
        if (!edge.source || !edge.dest)
            continue;
        // The crossings below do not tell registers with one path apart.
        if (ambiguous_ff_paths_.contains(edge.dest->hier_path) &&
            !sameCaptureDomain(edge.source->domain, edge.dest->domain)) {
            addUnsettled(edge.dest, 1);
            if (edge.control_only)
                exposed.insert(edge.dest);
        }
    }
    // What comes from a top-level input has no launching FF or crossing record.
    for (const auto& ff : ff_nodes_)
        if (ff->samples_input || !ff->outside_data.empty())
            addUnsettled(ff.get(), 1);
    auto takes = [](const std::vector<BitRoute>& routes, int bit) {
        return std::ranges::any_of(routes, [bit](const BitRoute& r) { return r.src_lo <= bit && bit < r.src_hi; });
    };
    // How many stages of its source `edge` is behind, one if the routes do not tell.
    auto stagesPassed = [&](const FFEdge& edge) {
        const auto& order = edge.source->shift_order;
        const auto taken = std::ranges::find_if(order, [&](int bit) { return takes(edge.bit_routes, bit); });
        return taken == order.end() ? 1 : static_cast<int>(taken - order.begin()) + 1;
    };
    std::vector<const FFNode*> samples;
    for (const auto& [ff, depth] : unsettled)
        samples.push_back(ff);
    for (size_t i = 0; i < samples.size(); ++i) {
        const auto out = edges_from_.find(samples[i]);
        if (out == edges_from_.end())
            continue;
        for (const auto* edge : out->second) {
            const int depth = unsettled.at(samples[i]) + stagesPassed(*edge);
            if (depth < required_stages_ && isSyncCopy(*edge, nullptr) && addUnsettled(edge->dest, depth))
                samples.push_back(edge->dest);
        }
    }
    for (const auto& c : crossings_) {
        const auto first = ff_by_path_.find(c.dest_signal);
        if (first == ff_by_path_.end() || first->second->shift_order.empty())
            continue;
        const auto* edge = findEdge(c.source_signal, c.dest_signal);
        if (!edge || edge->control_only || std::ranges::any_of(edge->bit_routes, &BitRoute::control))
            exposed.insert(first->second);
    }
    // The bits of a flop that hold the request. The others belong to other signals.
    using Lanes = std::vector<std::pair<int, int>>;
    auto whole = [](const FFNode& ff) { return Lanes{{0, ff.bitSpan()}}; };
    auto joined = [](Lanes lanes) {
        std::ranges::sort(lanes);
        Lanes out;
        for (const auto& lane : lanes)
            if (out.empty() || out.back().second < lane.first)
                out.push_back(lane);
            else
                out.back().second = std::max(out.back().second, lane.second);
        return out;
    };
    // The routes of a loop do not tell the bits apart.
    std::map<std::pair<const FFNode*, const FFNode*>, std::vector<BitRoute>> copied;
    auto exact = [&](const std::vector<BitRoute>& routes, const FFNode& source,
                     const FFNode& dest) -> const std::vector<BitRoute>& {
        if (!routes.empty() && std::ranges::all_of(routes, [](const auto& r) { return r.control || r.positional; }))
            return routes;
        const auto [it, added] = copied.try_emplace({&source, &dest});
        if (added)
            it->second = copiedBits(source, dest);
        return it->second;
    };
    // Where `edge` puts them: `w <= {s1, x}` holds the request in one bit, so `if (w)` waits for x as well.
    auto carry = [&](const FFEdge& edge, const Lanes& lanes, bool first = false) {
        const auto& ff = *edge.dest;
        // One bit, or one in each stage, that reads nothing but the request holds nothing else.
        const bool single = !ff.shift_order.empty() || (ff.bitSpan() == 1 && isSingleSourceFF(&ff));
        if (single && (lanes == whole(*edge.source) || !edge.bit_mapping_missing) &&
            std::ranges::all_of(edge.bit_routes, [&](const BitRoute& r) {
                return r.control || std::ranges::any_of(lanes, [&](const auto& lane) {
                           return lane.first <= r.src_lo && r.src_hi <= lane.second;
                       });
            }))
            return whole(ff);
        Lanes held;
        auto pass = [&](const std::vector<BitRoute>& routes, std::pair<int, int> lane, bool function) {
            for (const auto& r : routes) {
                const int lo = std::max(lane.first, r.src_lo), hi = std::min(lane.second, r.src_hi);
                if (r.control || lo >= hi || (!r.positional && !function))
                    continue;
                const std::pair taken = r.positional ? std::pair(lo - r.src_lo + r.dst_lo, hi - r.src_lo + r.dst_lo)
                                                     : std::pair(r.dst_lo, r.dst_hi);
                if (std::ranges::find(held, taken) == held.end())
                    held.push_back(taken);
            }
        };
        // The first stage can take a function of the request, which Ac_cdc02 reports. The later ones copy it.
        for (const auto& lane : lanes)
            pass(exact(edge.bit_routes, *edge.source, ff), lane, first);
        if (!ff.own_routes.empty())
            for (size_t i = 0; i < held.size(); ++i)
                pass(exact(ff.own_routes, ff, ff), held[i], false);
        return joined(held);
    };
    for (const auto& c : crossings_) {
        const auto first = ff_by_path_.find(c.dest_signal);
        if (first == ff_by_path_.end())
            continue;
        addUnsettled(first->second, 1);
        if (c.sync_type == SyncType::None || c.sync_type == SyncType::MuxSync || !c.source_domain)
            continue;
        // A status register that samples a stage must not hide the delay flop beside it.
        struct Step {
            const FFNode* ff;
            EnableChain chain;
            int depth;
            Lanes lanes;
        };
        // No stage counts in a chain that misses some, or whose first stage enables the others.
        const auto& order = first->second->shift_order;
        const bool counts =
            !missesRequiredStages(c) && (order.empty() || !takes(first->second->own_controls, order.front()));
        const int depth = counts ? 1 : std::numeric_limits<int>::min() / 2;
        const auto* incoming = findEdge(c.source_signal, c.dest_signal);
        std::vector<Step> steps{{first->second,
                                 {c.source_domain, first->second, {c.dest_domain}},
                                 depth,
                                 incoming ? carry(*incoming, whole(*incoming->source), true) : Lanes{}}};
        std::unordered_set<const FFNode*> seen{first->second};
        for (size_t i = 0; i < steps.size(); ++i) {
            const auto step = steps[i];
            if (step.depth < required_stages_)
                addUnsettled(step.ff, step.depth);
            if (step.lanes == whole(*step.ff)) {
                const auto [it, inserted] = synced_stage_source.try_emplace(step.ff, step.chain);
                if (!inserted && (it->second.source != step.chain.source || it->second.first != step.chain.first ||
                                  it->second.receivers != step.chain.receivers))
                    it->second.source = nullptr;
            }
            const auto out = edges_from_.find(step.ff);
            if (out == edges_from_.end())
                continue;
            for (const auto* edge : out->second) {
                const auto* stage = edge->dest;
                if (!isNextStage(*edge, i ? nullptr : incoming) || !seen.insert(stage).second)
                    continue;
                auto chain = step.chain;
                if (std::ranges::find(chain.receivers, stage->domain) == chain.receivers.end()) {
                    if (sameCaptureDomain(c.source_domain, stage->domain) ||
                        std::ranges::any_of(chain.receivers,
                                            [&](auto* d) { return !sameCaptureDomain(d, stage->domain); }))
                        continue;
                    chain.receivers.push_back(stage->domain);
                }
                steps.push_back({stage, std::move(chain), step.depth + stagesPassed(*edge), carry(*edge, step.lanes)});
            }
        }
    }
    auto flopAt = [this](const std::string& path) -> const FFNode* {
        const auto it = ff_by_declared_path_.find(path);
        return it == ff_by_declared_path_.end() ? nullptr : it->second;
    };
    // What a condition names: a flop, or one bit of it.
    struct Stage {
        const FFNode* ff = nullptr;
        int number = 1; // of the bit among the stages of a shift register, 0 if it is none
        int bit = -1;   // if it is one
        std::string select;
    };
    auto stageAt = [&](const std::string& path) -> Stage {
        if (const auto* ff = flopAt(path))
            return {ff, 1, ff->bitSpan() == 1 ? 0 : -1, {}};
        const auto open = path.ends_with(']') ? path.rfind('[') : 0;
        const auto* ff = open ? flopAt(path.substr(0, open)) : nullptr;
        Stage stage{ff, 0, -1, path.substr(open)};
        if (ff && ff->variable && !exposed.contains(ff))
            for (size_t i = 0; i < ff->shift_order.size(); ++i)
                if (BitModel::selectOf(*ff->variable, ff->shift_order[i]) == stage.select) {
                    stage.number = static_cast<int>(i) + 1;
                    stage.bit = ff->shift_order[i];
                }
        return stage;
    };
    auto isSettled = [&](const Stage& stage) {
        const auto it = unsettled.find(stage.ff);
        return it == unsettled.end() || it->second + stage.number > required_stages_;
    };
    // The flops that are a part of a variable each. `st <= '0` makes one that has the name of all of it.
    std::unordered_map<const slang::ast::ValueSymbol*, std::vector<const FFNode*>> parts;
    for (const auto& ff : ff_nodes_)
        if (ff->variable && !ff->parts.empty())
            parts[ff->variable].push_back(ff.get());
    // Of a shift register, the stages count that the edge reads.
    auto feedsSettled = [&](const FFEdge& edge) {
        const auto* ff = edge.source;
        return isSettled({ff}) ||
               (ff->variable && !edge.bit_mapping_missing && !edge.bit_routes.empty() &&
                std::ranges::all_of(edge.bit_routes, [&](const BitRoute& route) {
                    const auto stage = stageAt(ff->hier_path + BitModel::selectOf(*ff->variable, route.src_lo));
                    return route.control && route.src_hi == route.src_lo + 1 && stage.ff == ff && isSettled(stage);
                }));
    };
    // The flops with a synchronous reset that an unsettled flop can control, perhaps through that reset.
    std::unordered_set<const FFNode*> unsafe_resets;
    for (const auto& edge : edges_)
        if (edge.dest && !edge.dest->sync_resets.empty() &&
            (edge.control_only || std::ranges::any_of(edge.bit_routes, &BitRoute::control)) &&
            !(feedsSettled(edge) && edge.source->domain && edge.dest->domain &&
              sameCaptureDomain(edge.source->domain, edge.dest->domain)))
            unsafe_resets.insert(edge.dest);
    auto feeds = [&](const Stage& stage, const Stage& next) {
        if (stage.ff == next.ff)
            return stage.number && !stage.select.empty() && next.number == stage.number + 1;
        const auto out = edges_from_.find(stage.ff);
        return out != edges_from_.end() && std::ranges::any_of(out->second, [&](const FFEdge* edge) {
                   return edge->dest == next.ff && isNextStage(*edge) &&
                          ((stage.select.empty() && next.select.empty() &&
                            carry(*edge, whole(*stage.ff)) == whole(*next.ff)) ||
                           std::ranges::any_of(edge->bit_routes, [&](const BitRoute& r) {
                               return r.positional && r.src_lo <= stage.bit && stage.bit < r.src_hi &&
                                      stage.bit - r.src_lo + r.dst_lo == next.bit;
                           }));
               });
    };

    for (auto& c : crossings_) {
        if (c.sync_type != SyncType::None || c.category != ViolationCategory::Violation || !c.source_domain ||
            !c.dest_domain)
            continue;
        const auto dest = ff_by_path_.find(c.dest_signal);
        if (dest == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.dest_signal))
            continue;
        const FFNode& ff = *dest->second;
        if (ff.load_gates.empty())
            continue;
        const auto* data = findEdge(c.source_signal, c.dest_signal);
        if (!data || data->control_only)
            continue;
        auto isLocal = [&](const std::string& path, const Stage& signal) {
            return (ff.reset && ff.reset->is_async && ff.reset->declared_path == path) ||
                   (!signal.ff && !unsafe_resets.contains(&ff) &&
                    std::ranges::find(ff.sync_resets, path) != ff.sync_resets.end()) ||
                   (signal.ff && isSettled(signal) && signal.ff->domain &&
                    sameCaptureDomain(signal.ff->domain, c.dest_domain));
        };
        const bool local = std::ranges::all_of(ff.load_condition_reads,
                                               [&](const auto& path) { return isLocal(path, stageAt(path)); }) &&
                           std::ranges::all_of(ff.load_condition_bits, [&](const BitsRead& read) {
                               const auto it = parts.find(read.variable);
                               return it == parts.end() || std::ranges::all_of(it->second, [&](const FFNode* part) {
                                          return isLocal(part->hier_path, {part}) ||
                                                 std::ranges::none_of(part->parts, [&](const auto& bits) {
                                                     return bits.first < read.last && read.first < bits.second;
                                                 });
                                      });
                           });
        if (!local)
            continue;
        const FFEdge* overlap = nullptr;
        auto synced = [&](const FFNode* stage) {
            const auto it = stage ? synced_stage_source.find(stage) : synced_stage_source.end();
            if (it == synced_stage_source.end() || !sameCaptureDomain(it->second.source, c.source_domain) ||
                !std::ranges::all_of(it->second.receivers,
                                     [&](auto* d) { return sameCaptureDomain(d, c.dest_domain); }))
                return false;
            // A payload cannot qualify its own transfer. Distinct lanes
            // of one packed register are independent only with bit evidence.
            const auto* qualifier = findEdge(c.source_signal, it->second.first->hier_path);
            if (!qualifier)
                return true;
            if (!data->bit_mapping_missing && !qualifier->bit_mapping_missing && !data->bit_routes.empty() &&
                !qualifier->bit_routes.empty() && std::ranges::none_of(data->bit_routes, [&](const BitRoute& d) {
                    return std::ranges::any_of(qualifier->bit_routes, [&](const BitRoute& q) {
                        return d.src_lo < q.src_hi && q.src_lo < d.src_hi;
                    });
                }))
                return true;
            overlap = qualifier;
            return false;
        };
        std::string enable;
        const bool gated = std::all_of(ff.load_gates.begin(), ff.load_gates.end(), [&](const auto& gates) {
            return std::any_of(gates.begin(), gates.end(), [&](const LoadGate& gate) {
                auto stage = stageAt(gate.signal);
                if (!gate.partner.empty()) {
                    auto other = stageAt(gate.partner);
                    if (feeds(other, stage))
                        std::swap(stage, other);
                    if (!feeds(stage, other))
                        return false;
                }
                if (!stage.number || !synced(stage.ff))
                    return false;
                if (enable.empty())
                    enable = stage.ff->hier_path + stage.select;
                return true;
            });
        });
        if (!gated) {
            if (overlap) {
                c.rationale += " The enable depends on the same source as the payload. Disjoint bits are not proven.";
                if (extended_checks_ && ff.load_gates.size() == 1 && ff.load_gates.front().size() == 1 &&
                    ff.load_gates.front().front().partner.empty())
                    overlapping_enables_.emplace(data, overlap);
            }
            continue;
        }
        c.sync_type = SyncType::MuxSync;
        c.sync_stages.reset();
        c.category = ViolationCategory::Info;
        c.severity = Severity::Info;
        c.id = "INFO-" + std::to_string(++info_counter_);
        c.rule = "Ac_cdc01";
        c.recommendation = "MUX synchronizer detected: data captured under synchronized enable " + enable + ".";
        c.rationale = "The destination loads only under an enable synchronized from the source domain; the "
                      "protocol must hold the data stable until that enable is seen.";
    }
}

void SyncVerifier::applyHoldCheck(CrossingReport& row, HoldCheck check) {
    const bool proven = check.status == HoldCheck::Status::Proven;
    // A payload with receivers in several domains stays a CAUTION: the proof is about one of them.
    if (proven && row.recommendation.find("[Ac_cdc11]") == std::string::npos) {
        row.category = ViolationCategory::Info;
        row.severity = Severity::Info;
        row.id = "INFO-" + std::to_string(++info_counter_);
    } else {
        row.category = ViolationCategory::Caution;
        row.severity = Severity::Medium;
        row.id = "CAUTION-" + std::to_string(++caution_counter_);
    }
    row.rule = proven ? "Ac_cdc01" : "Ac_cdc15";
    row.hold_check = std::move(check);
}

namespace {
struct StageRead {
    const FFNode* dest; // null when the destination position is unknown
    int offset, lo, hi;

    static StageRead of(const FFNode* dest, const BitRoute& route) {
        return {route.positional ? dest : nullptr, route.dst_lo - route.src_lo, route.src_lo, route.src_hi};
    }
    auto operator<=>(const StageRead&) const = default;
};

bool repeatedRead(const FFEdge* incoming, std::vector<StageRead>& uses) {
    if (uses.size() < 2)
        return false;
    // An if/else can spell the same wiring as a word and as slices.
    // Merge equal physical readers before looking for shared input bits.
    std::ranges::sort(uses);
    size_t count = 0;
    for (const auto& use : uses) {
        if (use.dest && count) {
            auto& prev = uses[count - 1];
            if (use.dest == prev.dest && use.offset == prev.offset && use.lo <= prev.hi) {
                prev.hi = std::max(prev.hi, use.hi);
                continue;
            }
        }
        uses[count++] = use;
    }
    uses.resize(count);
    std::ranges::sort(uses, {}, &StageRead::lo);
    int end = 0;
    for (const auto& use : uses) {
        // A shared middle bit may belong to a different launch.
        if (use.lo < end && usesCapturedBit(incoming, {use.lo, std::min(end, use.hi), 0, 0, false, false}))
            return true;
        end = std::max(end, use.hi);
    }
    return false;
}
} // namespace

std::vector<std::pair<size_t, const FFNode*>> SyncVerifier::detectFanoutBeforeSync() {
    std::vector<std::pair<size_t, const FFNode*>> out;
    for (auto& crossing : crossings_) {
        const auto type = crossing.sync_type; // each of these starts as a chain of flops
        if (!isFlopChainSync(type) && type != SyncType::Handshake && type != SyncType::PulseSync &&
            type != SyncType::GrayCode && type != SyncType::AsyncFIFO)
            continue;

        // Find the first sync FF via hash index
        auto ff_it = ff_by_path_.find(crossing.dest_signal);
        if (ff_it == ff_by_path_.end()) continue;
        const FFNode* first_sync = ff_it->second;
        // Only the last stage is read, or any but the first.
        if (first_sync->shift_stages || first_sync->enabled_shift || first_sync->proven_shift)
            continue;

        const auto* incoming = findEdge(crossing.source_signal, crossing.dest_signal);
        // Distinct lanes may have separate second flops. Conversely, two
        // bits of the same second register can sample one first-stage bit.
        std::vector<StageRead> uses;
        bool consumed = false;           // by anything but a second flop
        const FFNode* unclear = nullptr; // a second flop that may take in one bit twice
        const auto* inverter = invertingStage(incoming);
        for (const auto& own : first_sync->own_routes) {
            if (!usesCapturedBit(incoming, own) || (own.positional && own.src_lo == own.dst_lo))
                continue; // another bit, or one that holds its value
            uses.push_back(StageRead::of(first_sync, own));
            // The second stage can occupy a different bit of the first register.
            consumed |= !own.positional || sharesDestBits(*first_sync, *first_sync, own);
        }
        if (auto out = edges_from_.find(first_sync); out != edges_from_.end()) {
            for (const auto* edge : out->second) {
                if (!edge->dest)
                    continue;
                if (edge->bit_routes.empty()) {
                    uses.push_back({nullptr, 0, 0, first_sync->width});
                    continue;
                }
                const bool copies =
                    edge == inverter ||
                    (!edge->has_comb_logic && !edge->dest->overlaps &&
                     (!edge->indexed_write || edge->dest->proven_shift) &&
                     sameCaptureDomain(edge->dest->domain, first_sync->domain) && !sharesDestBits(*edge) &&
                     (edge->dest->proven_shift || std::ranges::all_of(edge->bit_routes, &BitRoute::positional) ||
                      !isMixture(*edge->dest)));
                const auto direct = copies ? std::nullopt : directStageBit(*edge, incoming);
                if (direct && edge->source->width == 1)
                    crossing.rationale += " " + edge->dest->hier_path + " copies " + edge->source->hier_path +
                                          " when enabled and retains its value otherwise outside reset.";
                else if (direct)
                    explainStageRead(crossing, *edge, direct->src_lo, &*direct);
                bool vague = false; // a route without positions, as from a loop: do two bits take in the same one?
                for (const auto& route : edge->bit_routes) {
                    if (!usesCapturedBit(incoming, route))
                        continue;
                    uses.push_back(StageRead::of(edge->dest, route));
                    const bool sameReader =
                        direct && route.positional && route.dst_lo - route.src_lo == direct->dst_lo - direct->src_lo;
                    consumed |= route.control || (!copies && !sameReader) ||
                                (route.broadcast && route.dst_hi - route.dst_lo > 1);
                    vague |= !route.positional && route.dst_hi - route.dst_lo > 1;
                }
                if (vague && !consumed) {
                    const auto twice = readsTwice(*first_sync, *edge->dest, [&](int bit) {
                        return usesCapturedBit(incoming, {bit, bit + 1, 0, 0, true, false});
                    });
                    consumed = twice.value_or(false);
                    if (!twice)
                        unclear = edge->dest;
                }
            }
        }
        const bool fanout =
            consumed || repeatedRead(incoming, uses) || std::ranges::any_of(first_sync->other_reads, [&](auto bits) {
                return usesCapturedBit(incoming, {bits.first, bits.second, 0, 0, true, false});
            });

        // A packed shift exposes its final stage in the same register.
        // Only a tap overlapping the incoming lane exposes the first stage.
        const auto outputs = outputs_.find(first_sync);
        const OutputRoute* tap = nullptr;
        if (outputs != outputs_.end() && (!first_sync->self_shift || (incoming && !incoming->bit_routes.empty()))) {
            for (const auto* route : outputs->second) {
                if (usesCapturedBit(incoming, route->bits)) {
                    tap = route;
                    break;
                }
            }
        }
        if (tap || fanout) {
            if (tap)
                crossing.rationale += " First stage drives output " + tap->port + " before synchronization completes.";
            // Using the first (metastable) stage anywhere else is the same
            // defect as consuming a one-stage synchronizer, which gates as a
            // VIOLATION; only the second stage may fan out.
            crossing.category = ViolationCategory::Violation;
            crossing.severity = Severity::High;
            if (!crossing.id.starts_with("VIOLATION-"))
                crossing.id = "VIOLATION-" + std::to_string(++violation_counter_);
            crossing.rule = "Ac_cdc05";
            crossing.recommendation =
                tap ? "[Ac_cdc05] First stage drives an output before synchronization completes."
                    : "[Ac_cdc05] Data used before completing sync chain. First sync FF has multiple fanouts.";
        } else if (unclear) {
            out.emplace_back(&crossing - crossings_.data(), unclear);
        }
    }
    return out;
}

void SyncVerifier::detectNonPow2FIFO() {
    // Phase 5b pairs two proven Gray pointers with one storage instance.
    // Its unpacked array bound survives parameter folding. A Gray code
    // proof alone does not establish that the address stays in bounds.
    std::unordered_map<std::string, int> nonPow2Depth;
    for (const auto& c : crossings_) {
        const auto& fifo = c.fifo_structure;
        if (!fifo || !fifo->gray_proven || fifo->role != "storage")
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal))
            continue;
        const int depth = src->second->storage_depth;
        if (depth > 0 && !isPowerOf2(depth))
            nonPow2Depth.emplace(fifo->instance_path, depth);
    }
    for (auto& c : crossings_) {
        const auto& fifo = c.fifo_structure;
        if (!fifo || !fifo->gray_proven || (fifo->role != "write_pointer" && fifo->role != "read_pointer") ||
            c.category != ViolationCategory::Info || !isFlopChainSync(c.sync_type) ||
            (!c.rule.empty() && c.rule != "Ac_cdc01"))
            continue;
        const auto depth = nonPow2Depth.find(fifo->instance_path);
        if (depth == nonPow2Depth.end())
            continue;
        c.category = ViolationCategory::Caution;
        c.severity = Severity::Medium;
        c.id = "CAUTION-" + std::to_string(++caution_counter_);
        c.rule = "Ac_cdc07";
        c.recommendation = "[Ac_cdc07] Non-power-of-2 FIFO storage at " + fifo->instance_path + " (" +
                           std::to_string(depth->second) + " entries). Verify pointer wrap and address bounds.";
    }

    // A pointer that crosses as one bus is a single flop-chain crossing,
    // never AsyncFIFO/GrayCode (those labels need per-bit crossings), and
    // an explicit wrap compare is exactly what breaks the gray-counter
    // proof -- so restricting this check to those labels made Ac_cdc07
    // unreachable for the bus shape. A synchronized multi-bit crossing
    // whose source leaf reads as a FIFO pointer is therefore also a
    // candidate; the wrap evidence below still decides. A finding a more
    // specific rule already owns (comb-before-sync, reconvergence, early
    // fanout, reset) stands, as does a Johnson counter, whose encoding
    // answers the wrap question.
    //
    // Limitation: This does not inspect RTL parameters from parent modules.
    // The fallback relies on pointer width and crossing count. Its wrap
    // evidence must be in the source flop's own fanin: a compare hidden
    // behind a next-value net is not followed.

    auto pointerLike = [](const std::string& path) {
        std::string leaf = path.substr(path.rfind('.') + 1);
        std::transform(leaf.begin(), leaf.end(), leaf.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (auto& pat : {"ptr", "addr", "fifo", "gray", "gry"})
            if (leaf.find(pat) != std::string::npos)
                return true;
        return false;
    };

    // Group candidate crossings by source prefix
    std::unordered_map<std::string, std::vector<size_t>> prefix_groups;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (c.sync_type == SyncType::AsyncFIFO || c.sync_type == SyncType::GrayCode) {
            prefix_groups[extractPrefix(c.source_signal)].push_back(i);
            continue;
        }
        if (!isFlopChainSync(c.sync_type))
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01" && c.rule != "Ac_cdc04")
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal) || src->second->width < 2 ||
            src->second->twisted_ring || !pointerLike(c.source_signal))
            continue;
        prefix_groups[extractPrefix(c.source_signal)].push_back(i);
    }

    for (auto& [prefix, indices] : prefix_groups) {
        if (indices.empty())
            continue;

        // Pointer width: per-bit crossings count once each; a bus crossing
        // carries the source flop's width.
        uint64_t bit_width = indices.size();
        for (auto idx : indices) {
            const auto ff_it = ff_by_path_.find(crossings_[idx].source_signal);
            if (ff_it != ff_by_path_.end())
                bit_width = std::max(bit_width, static_cast<uint64_t>(ff_it->second->width));
        }

        // Check if the source FF has fanin suggesting a wrap-around comparison
        // (i.e., non-natural overflow → non-power-of-2 depth).
        // Heuristic: look for any source FF whose fanin contains a constant
        // or a signal matching "depth", "size", "entries" patterns. A wrap
        // compare usually guards the load (`if (ptr == depth) ptr <= 0`)
        // rather than feeding its data input, so the condition reads count
        // as the same evidence.
        bool has_wrap_comparison = false;
        for (auto idx : indices) {
            auto ff_it = ff_by_path_.find(crossings_[idx].source_signal);
            if (ff_it == ff_by_path_.end())
                continue;
            const FFNode* src_ff = ff_it->second;
            std::vector<std::string> evidence = src_ff->fanin_signals;
            evidence.insert(evidence.end(), src_ff->capture_conditions.begin(), src_ff->capture_conditions.end());
            evidence.insert(evidence.end(), src_ff->load_condition_reads.begin(), src_ff->load_condition_reads.end());
            for (auto& fanin : evidence) {
                std::string lower_fanin = fanin;
                std::transform(lower_fanin.begin(), lower_fanin.end(), lower_fanin.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lower_fanin.find("depth") != std::string::npos || lower_fanin.find("size") != std::string::npos ||
                    lower_fanin.find("entries") != std::string::npos) {
                    has_wrap_comparison = true;
                    break;
                }
            }
            if (has_wrap_comparison) break;
        }

        // If bit_width is such that 2^bit_width is NOT the natural depth
        // (i.e., the pointer width could hold more states than needed),
        // and there's evidence of wrap-around, flag it.
        // With pure natural overflow (no wrap), 2^bit_width IS the depth → power of 2.
        // With explicit wrap, the depth is likely non-power-of-2.
        if (has_wrap_comparison) {
            for (auto idx : indices) {
                auto& c = crossings_[idx];
                // Don't downgrade Johnson counters
                if (c.sync_type == SyncType::JohnsonCounter) continue;

                c.category = ViolationCategory::Caution;
                c.severity = Severity::Medium;
                if (c.id.find("CAUTION") == std::string::npos)
                    c.id = "CAUTION-" + std::to_string(++caution_counter_);
                c.rule = "Ac_cdc07";
                c.recommendation = "[Ac_cdc07] Non-power-of-2 FIFO depth suspected (pointer width " +
                    std::to_string(bit_width) + " bits with wrap-around logic). "
                    "Verify Gray code wrap logic or use Johnson counter encoding.";
            }
        }
    }
}

void SyncVerifier::detectJohnsonCounter() {
    // A Johnson counter (FFNode::twisted_ring) changes at most one bit per
    // clock, so its bits may cross on separate synchronizers or as one bus,
    // and those crossings do not reconverge harmfully. Only that structure
    // counts: a binary counter or accumulator also reads its own bits. A
    // finding the encoding does not answer (logic before the synchronizer,
    // fan-out of its first stage, ...) stands.
    for (auto& c : crossings_) {
        if (c.sync_type != SyncType::AsyncFIFO && c.sync_type != SyncType::GrayCode && !isFlopChainSync(c.sync_type))
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01" && (extended_checks_ || c.rule != "Ac_cdc03"))
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal) || !src->second->twisted_ring)
            continue;
        const int bits = src->second->width;
        c.sync_type = SyncType::JohnsonCounter;
        c.category = ViolationCategory::Info;
        c.severity = Severity::Info;
        c.rule = "Ac_cdc01";
        // As in Phase 1, a chain short of --sync-stages keeps its id for enforceRequiredStages.
        if (!missesRequiredStages(c) && !c.id.starts_with("INFO-"))
            c.id = "INFO-" + std::to_string(++info_counter_);
        c.recommendation = "Johnson counter synchronizer detected (" + std::to_string(bits) + "-bit, " +
                           std::to_string(2 * bits) + " states): one bit changes per clock.";
    }
}

void SyncVerifier::detectClockAsData() {
    if (!clock_db_) return;

    // A leaf name is not a clock identity: `d_i` can be a clock in one
    // primitive and an ordinary data port in thousands of sibling flops.
    // Resolve the nearest scoped clock net instead of matching names across
    // unrelated instances. Unqualified root nets are only used by FFs in the
    // top instance itself, where the net names represent top clock ports.
    for (auto& ff : ff_nodes_) {
        auto last_dot = ff->hier_path.rfind('.');
        if (last_dot == std::string::npos)
            continue;
        const std::string ff_scope = ff->hier_path.substr(0, last_dot);
        const std::string& module_scope = ff->module_path.empty() ? ff_scope : ff->module_path;

        auto inputs = ff->fanin_signals;
        inputs.insert(inputs.end(), ff->stored_inputs.begin(), ff->stored_inputs.end());
        for (auto& fanin : inputs) {
            const ClockNet* clock_net = nullptr;
            std::string scope = ff_scope;
            while (!scope.empty()) {
                auto it = clock_db_->net_by_path.find(scope + "." + fanin);
                if (it != clock_db_->net_by_path.end()) {
                    clock_net = it->second;
                    break;
                }
                if (scope == module_scope)
                    break;
                auto dot = scope.rfind('.');
                if (dot == std::string::npos)
                    break;
                scope.resize(dot);
            }
            // A signal that is named by a path, such as bus.clk, has its full path.
            if (!clock_net && (module_scope.find('.') == std::string::npos ||
                               fanin.starts_with(ff->hier_path.substr(0, ff->hier_path.find('.') + 1)))) {
                auto it = clock_db_->net_by_path.find(fanin);
                if (it != clock_db_->net_by_path.end())
                    clock_net = it->second;
            }
            // A toggle divider reads its own Q to compute the next Q. Once
            // that Q is promoted to a generated clock, this self-feedback
            // must not masquerade as another FF sampling a clock as data.
            if (clock_net && (clock_net->hier_path == ff->hier_path || clock_net->hier_path == ff->declared_path))
                continue;
            if (clock_net && clock_net->source && (!ff->domain || ff->domain->source != clock_net->source)) {
                // Clock signal used as data input
                CrossingReport report;
                report.source_domain = nullptr;
                report.dest_domain = ff->domain;
                report.source_signal = clock_net->hier_path;
                report.dest_signal = ff->hier_path;
                report.sync_type = SyncType::None;
                report.category = ViolationCategory::Caution;
                report.severity = Severity::Medium;
                report.id = "CAUTION-" + std::to_string(++caution_counter_);
                report.rule = "Ac_cdc09";
                report.recommendation = "[Ac_cdc09] Clock signal used as data input";
                crossings_.push_back(std::move(report));
                break; // one report per FF
            }
        }
    }
}

void SyncVerifier::detectDataAsClock() {
    if (!clock_db_)
        return;

    AliasPredecessors predecessors;
    addPredecessors(predecessors, clock_db_->directed_aliases);

    for (const auto& clock : clock_db_->sources) {
        // An explicitly modeled generated clock carries timing intent. This
        // rule is for an inferred clock driven by a register's data output.
        if (clock->type != ClockSource::Type::AutoDetected)
            continue;

        const std::string& origin = clock->origin_signal.empty() ? clock->name : clock->origin_signal;
        if (origin.empty())
            continue;

        const auto resolution = findUniqueFFDriver(origin, ff_by_path_, predecessors, ambiguous_ff_paths_);
        const FFNode* driver = resolution ? resolution->ff : nullptr;
        if (!driver || !driver->domain || driver->domain->source == clock.get())
            continue;

        const FFNode* sink = nullptr;
        for (const auto& ff : ff_nodes_) {
            if (ff->domain && ff->domain->source == clock.get()) {
                sink = ff.get();
                break;
            }
        }
        if (!sink)
            continue;

        CrossingReport report;
        report.id = "CAUTION-" + std::to_string(++caution_counter_);
        report.category = ViolationCategory::Caution;
        report.severity = Severity::Medium;
        report.source_signal = driver->hier_path;
        report.dest_signal = sink->hier_path;
        report.source_domain = driver->domain;
        report.dest_domain = sink->domain;
        report.rule = "Ac_cdc10";
        report.recommendation = "[Ac_cdc10] Registered data is used as a clock; "
                                "declare and constrain an intentional generated clock or use a clock enable";
        report.rationale = "An auto-detected clock is driven by an FF output "
                           "from another domain, with no generated-clock declaration.";
        crossings_.push_back(std::move(report));
    }
}

void SyncVerifier::detectMultiDomainCrossing() {
    // Group crossings by source_signal
    std::unordered_map<std::string, std::vector<size_t>> source_groups;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!c.dest_domain) continue;
        // Only consider actual domain crossings (not clock-as-data etc.)
        if (!c.source_domain || c.relationship == "gated")
            continue;
        source_groups[c.source_signal].push_back(i);
    }

    for (auto& [signal, indices] : source_groups) {
        std::unordered_set<const ClockDomain*> dest_domains;
        const bool multiple = std::ranges::any_of(indices, [&](auto idx) {
            const auto* dest = crossings_[idx].dest_domain;
            return dest_domains.insert(dest).second && std::ranges::any_of(dest_domains, [&](const auto* prior) {
                       return !sameCaptureDomain(prior, dest);
                   });
        });
        if (!multiple)
            continue;

        // Only shared launch bits fan out. Keep scalar and unknown sources
        // conservative, and treat an unresolved branch as reading the whole bus.
        const auto source = ff_by_path_.find(signal);
        const int width = source == ff_by_path_.end() ? 0 : source->second->bitSpan();
        std::unordered_set<size_t> shared;
        const bool sliced = width > 1 && !ambiguous_ff_paths_.contains(signal);
        if (sliced) {
            struct Use {
                int lo, hi;
                size_t index;
            };
            std::vector<Use> uses;
            for (auto idx : indices) {
                const auto& dest = crossings_[idx].dest_signal;
                const auto* edge = findEdge(signal, dest);
                if (!edge || edge->bit_mapping_missing || edge->bit_routes.empty() ||
                    ambiguous_ff_paths_.contains(dest) || std::ranges::any_of(edge->bit_routes, [&](const BitRoute& r) {
                        return r.src_lo < 0 || r.src_hi <= r.src_lo || r.src_hi > width;
                    })) {
                    uses.push_back({0, width, idx});
                    continue;
                }
                for (const auto& route : edge->bit_routes)
                    uses.push_back({route.src_lo, route.src_hi, idx});
            }

            // Sweep intervals by start instead of pairing all receivers.
            // Earlier overlaps have an end past our start. Later overlaps
            // have a start before our end, even for nested intervals.
            std::ranges::sort(uses, {}, &Use::lo);
            std::unordered_map<const ClockDomain*, int> ends;
            for (const auto& use : uses) {
                const auto* domain = crossings_[use.index].dest_domain;
                for (const auto& [other, end] : ends)
                    if (end > use.lo && !sameCaptureDomain(domain, other)) {
                        shared.insert(use.index);
                        break;
                    }
                ends[domain] = std::max(ends[domain], use.hi);
            }
            std::unordered_map<const ClockDomain*, int> starts;
            for (auto it = uses.rbegin(); it != uses.rend(); ++it) {
                const auto* domain = crossings_[it->index].dest_domain;
                for (const auto& [other, start] : starts)
                    if (start < it->hi && !sameCaptureDomain(domain, other)) {
                        shared.insert(it->index);
                        break;
                    }
                starts[domain] = it->lo;
            }
        }

        for (auto idx : indices) {
            if (sliced && !shared.contains(idx))
                continue;
            auto& c = crossings_[idx];
            if (c.category == ViolationCategory::Waived) continue;
            // For INFO crossings, upgrade to CAUTION
            if (c.category == ViolationCategory::Info) {
                c.category = ViolationCategory::Caution;
                c.severity = Severity::Medium;
                c.id = "CAUTION-" + std::to_string(++caution_counter_);
            }
            // Annotate with Ac_cdc11 (supplement, don't replace existing rule)
            if (c.rule.empty()) c.rule = "Ac_cdc11";
            if (!c.recommendation.empty())
                c.recommendation += c.recommendation.ends_with('.') ? " " : ". ";
            c.recommendation += "[Ac_cdc11] Signal crosses to multiple clock domains independently";
        }
    }
}

void SyncVerifier::detectQuasiStaticSignals() {
    // For each crossing, check if the source signal might be quasi-static
    // Heuristic: signal name contains cfg_, config_, mode_, static_
    // or the source FF has no dynamic data input (empty fanin)
    size_t n = crossings_.size(); // snapshot size to avoid iterating new entries
    for (size_t ci = 0; ci < n; ++ci) {
        // Use index-based access throughout — auto& would dangle if push_back reallocates
        if (crossings_[ci].relationship == "gated")
            continue;
        std::string src_leaf = crossings_[ci].source_signal;
        auto dot = src_leaf.rfind('.');
        if (dot != std::string::npos) src_leaf = src_leaf.substr(dot + 1);

        std::string lower_leaf = src_leaf;
        std::transform(lower_leaf.begin(), lower_leaf.end(),
                       lower_leaf.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        bool is_quasi_static = false;
        for (auto& pat : {"cfg_", "config_", "mode_", "static_"}) {
            if (lower_leaf.find(pat) != std::string::npos) {
                is_quasi_static = true;
                break;
            }
        }

        if (!is_quasi_static) {
            // Also check if source FF has no dynamic data input
            auto ff_it = ff_by_path_.find(crossings_[ci].source_signal);
            if (ff_it != ff_by_path_.end()) {
                const FFNode* src_ff = ff_it->second;
                if (src_ff->fanin_signals.empty()) {
                    is_quasi_static = true;
                }
            }
        }

        if (is_quasi_static) {
            // Add a separate INFO report for the quasi-static hint
            CrossingReport report;
            report.source_domain = crossings_[ci].source_domain;
            report.dest_domain = crossings_[ci].dest_domain;
            report.source_signal = crossings_[ci].source_signal;
            report.dest_signal = crossings_[ci].dest_signal;
            // A flop-chain label is only complete with its stage count.
            report.sync_type = crossings_[ci].sync_type;
            report.sync_stages = crossings_[ci].sync_stages;
            report.category = ViolationCategory::Info;
            report.severity = Severity::Info;
            report.id = "INFO-" + std::to_string(++info_counter_);
            report.rule = "Ac_cdc12";
            report.recommendation = "[Ac_cdc12] Potentially quasi-static signal "
                "-- verify data stability before use";
            crossings_.push_back(std::move(report));
        }
    }
}

} // namespace sv_cdccheck
