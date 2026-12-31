#include "bit_model.h"
#include "row_range.h"
#include "sv-cdccheck/sync_verifier.h"
#include "slang/ast/Scope.h"
#include "slang/ast/symbols/ValueSymbol.h"
#include "slang/ast/types/Type.h"

#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace sv_cdccheck {

namespace {

struct Bits {
    int lo;
    int hi;
    int stride = 0, count = 1;

    std::string label() const {
        return "[" + (hi == lo + 1 ? "" : std::to_string(hi - 1) + ":") + std::to_string(lo) + "]";
    }
};

Bits project(Bits input, const BitRoute& route) {
    const int lo = std::max(input.lo, route.src_lo);
    const int hi = std::min(input.hi, route.src_hi);
    if (lo >= hi)
        return {0, 0};
    if (!route.positional)
        return {route.dst_lo, route.dst_hi};
    return {lo - route.src_lo + route.dst_lo, hi - route.src_lo + route.dst_lo};
}

// Map each reached bit back to the first flop. A reduction over
// multiple lanes loses the correspondence and cannot disprove a join.
struct Capture {
    int offset = 0;
    bool positional = true;

    Capture through(Bits input, const BitRoute& route) const {
        if (!positional)
            return *this;
        if (route.positional || route.word_aligned)
            return {offset + (route.src_lo - route.dst_lo), true};
        const int lo = std::max(input.lo, route.src_lo);
        const int hi = std::min(input.hi, route.src_hi);
        return {hi == lo + 1 ? offset + lo : -1, false};
    }

    Capture shifted(int delta) const { return positional ? Capture{offset + delta, true} : *this; }

    bool sameLanes(Capture other, Bits overlap) const {
        if (positional == other.positional)
            return offset == other.offset && (positional || offset >= 0);
        return overlap.hi == overlap.lo + 1 &&
               offset + (positional ? overlap.lo : 0) == other.offset + (other.positional ? overlap.lo : 0);
    }
};

struct Arrival {
    size_t index;
    int depth;
    std::string_view op;
    bool control;
    Capture capture;
    const FFNode* from = nullptr;
    Capture previous{};

    Arrival shifted(int delta) const {
        auto copy = *this;
        copy.capture = capture.shifted(delta);
        copy.previous = previous.shifted(delta);
        return copy;
    }
};

// Each path from either register to this D input must pass through a
// positive case match. Priority alone cannot separate overlapping decodes.
struct CaseRead {
    const BitGraph& graph;
    const BitModel::CaseMatches& matches;
    const slang::ast::ValueSymbol* left;
    const slang::ast::ValueSymbol* right;

    struct Reads {
        unsigned sources = 0;
        unsigned unguarded = 0;
    };
    std::unordered_map<Bit, Reads> seen{};
    std::set<Bit> a{}, b{};
    bool unknown = false;

    void guard(Bit when, Reads& data, const Reads& control) {
        if (!matches.contains(when))
            return;
        if (control.sources)
            unknown = true;
        if (data.unguarded & 1)
            a.insert(when);
        if (data.unguarded & 2)
            b.insert(when);
        data.unguarded = 0;
    }

    Reads read(Bit value, size_t depth = 0) {
        using Kind = BitGraph::Kind;
        if (unknown || BitGraph::isConstant(value))
            return {};
        if (depth > 1536 || seen.size() >= 65536) {
            unknown = true;
            return {};
        }
        const auto [it, fresh] = seen.try_emplace(value >> 1);
        auto& result = it->second;
        if (!fresh)
            return result;
        const auto& node = graph.node(value);
        if (BitGraph::isLeaf(node)) {
            if (node.kind == Kind::Register) {
                const auto* symbol = graph.leafOf(value).symbol;
                result.sources = result.unguarded = symbol == left ? 1u : symbol == right ? 2u : 0u;
            } else if (node.kind != Kind::Input) {
                unknown = true;
            }
            return result;
        }
        const bool mux = node.kind == Kind::Mux;
        auto yes = read(mux ? node.b : node.a, depth + 1);
        auto no = read(mux ? node.c : node.b, depth + 1);
        if (mux) {
            const auto control = read(node.a, depth + 1);
            if (control.sources)
                unknown = true;
            guard(node.a, yes, control);
            guard(BitGraph::invert(node.a), no, control);
        } else if (node.kind == Kind::And) {
            // A mux with a constant arm folds to an AND, possibly inverted.
            guard(node.a, no, yes);
            guard(node.b, yes, no);
        }
        result = {yes.sources | no.sources, yes.unguarded | no.unguarded};
        return result;
    }

    // An asserted conjunction implies each component. Even on a wide bus,
    // one opposite literal proves that two addresses cannot match together.
    std::set<Bit> terms(Bit root) const {
        Word work{root};
        std::set<Bit> found;
        for (size_t i = 0; i < work.size() && i < 256; ++i) {
            const auto bit = work[i];
            const auto& node = graph.node(bit);
            if (!found.insert(bit).second || (bit & 1) || node.kind != BitGraph::Kind::And)
                continue;
            work.push_back(node.a);
            work.push_back(node.b);
        }
        return found;
    }

    bool exclusive(Bit root) {
        const auto data = read(root);
        if (unknown || data.sources != 3 || data.unguarded || a.empty() || b.empty() || a.size() * b.size() > 64)
            return false;
        for (Bit x : a) {
            const auto required = terms(x);
            for (Bit y : b)
                if (std::ranges::none_of(terms(y), [&](Bit bit) { return required.contains(BitGraph::invert(bit)); }))
                    return false;
        }
        return true;
    }
};

struct ReadSelections {
    BitModel::CaseMatches matches;
    std::optional<BitModel> model;
    size_t remaining = 1024;
    std::map<std::tuple<const FFNode*, size_t, size_t>, uint64_t> proven;

    static uint64_t mask(Bits bits) {
        if (bits.lo < 0 || bits.hi > 64 || bits.hi <= bits.lo)
            return 0;
        return (~uint64_t{0} >> (64 - (bits.hi - bits.lo))) << bits.lo;
    }

    bool excludes(const Arrival& a, const Arrival& b, const FFNode* sink, Bits bits) {
        if (a.index == b.index || !a.from || !b.from || a.control || b.control || !mask(bits))
            return false;
        const auto [i, j] = std::minmax(a.index, b.index);
        if (a.from == b.from) {
            // Both walks continued through the very same captured bit. A
            // later independent path or another lane must still be compared.
            if (!a.previous.sameLanes(b.previous, bits))
                return false;
            const auto lane = a.previous.offset;
            const auto carried =
                mask(a.previous.positional ? Bits{bits.lo + lane, bits.hi + lane} : Bits{lane, lane + 1});
            const auto it = proven.find({a.from, i, j});
            if (!carried || it == proven.end() || (it->second & carried) != carried)
                return false;
        } else {
            if (!sink || !sink->variable || !sink->parts.empty() || sink->width > 64 || !a.from->variable ||
                !b.from->variable || a.from->variable == b.from->variable || !remaining ||
                (!a.op.empty() && a.op != "?:") || (!b.op.empty() && b.op != "?:"))
                return false;
            try {
                if (!model)
                    model.emplace(sink->variable->getParentScope()->getCompilation(), matches);
                const auto word = model->value(*sink->variable);
                if (bits.hi > int(word.size()) || word.size() != size_t(sink->width))
                    return false;
                for (int k = bits.lo; k < bits.hi; ++k) {
                    if (!remaining || model->graph.node(word[k]).kind != BitGraph::Kind::Register)
                        return false;
                    --remaining;
                    CaseRead proof{model->graph, matches, a.from->variable, b.from->variable};
                    if (!proof.exclusive(model->next(word[k])))
                        return false;
                }
            } catch (const BitGraph::TooLarge&) {
                remaining = 0;
                return false;
            }
        }
        if (sink)
            proven[{sink, i, j}] |= mask(bits);
        return true;
    }
};

struct Stage {
    const FFNode* ff;
    Bits bits;
    size_t index;
    int depth;
    Capture capture;
};

struct SourceGroup {
    // A source bit can feed distinct first-stage lanes in one packed register.
    // Count a lane only once even if its second stage copies it twice.
    struct Lane {
        size_t index;
        int offset; // first-stage position relative to source
        int copies;
        auto operator<=>(const Lane&) const = default;
    };
    std::map<int, std::vector<std::pair<Lane, bool>>> events;
    std::set<size_t> indices;

    void record(size_t index, Bits range, int offset = 0, int copies = 1) {
        indices.insert(index);
        events[range.lo].emplace_back(Lane{index, offset, copies}, true);
        events[range.hi].emplace_back(Lane{index, offset, copies}, false);
    }

    // Several second-stage slices may overlap. Count each first-stage
    // position once, without expanding a broadcast into individual bits.
    static size_t chains(const std::map<Lane, int>& active) {
        size_t total = 0, previous = 0;
        int64_t end = 0;
        for (const auto& [lane, count] : active) {
            if (!total || previous != lane.index)
                end = lane.offset;
            const auto next = int64_t(lane.offset) + lane.copies;
            if (next > end) {
                total += size_t(next - std::max(end, int64_t(lane.offset)));
                end = next;
            }
            previous = lane.index;
        }
        return total;
    }
};

// Disjoint intervals keep a whole-register copy cheap. A later path
// meeting an occupied bit has witnesses there: every distinct arrival
// is kept, because the first witness may be an exempt join (asynchronous
// launch domains) while a later pair shares a launch domain. A distinct
// arrival travels further even over occupied bits, or that later pair
// would never meet; each identity crosses each bit once, so feedback
// terminates without a depth limit.
struct Segment {
    int hi;
    std::vector<Arrival> paths;
};
using Arrivals = std::map<int, Segment>;

void visitBits(Arrivals& seen, Bits bits, Arrival arrival, auto&& fresh, auto&& join) {
    auto it = seen.upper_bound(bits.lo);
    if (it != seen.begin() && std::prev(it)->second.hi > bits.lo)
        --it;
    while (bits.lo < bits.hi) {
        if (it == seen.end() || bits.lo < it->first) {
            const int end = it == seen.end() ? bits.hi : std::min(bits.hi, it->first);
            seen.emplace_hint(it, bits.lo, Segment{end, {arrival}});
            fresh(Bits{bits.lo, end});
            bits.lo = end;
        } else {
            // Split the segment at the overlap so this arrival is only
            // recorded as a witness on the bits it actually reached.
            if (it->first < bits.lo) {
                Segment head{bits.lo, it->second.paths};
                auto tail = seen.emplace_hint(std::next(it), bits.lo, Segment{it->second.hi, it->second.paths});
                it->second = std::move(head);
                it = tail;
            }
            const int end = std::min(it->second.hi, bits.hi);
            if (end < it->second.hi)
                seen.emplace_hint(std::next(it), end, Segment{it->second.hi, it->second.paths});
            it->second.hi = end;
            for (auto& path : it->second.paths) {
                if (path.index != arrival.index || path.depth != arrival.depth)
                    join(path, arrival, Bits{bits.lo, end});
                // A later comparison must not use one witness as proof for
                // a second route of this arrival.
                if (path.index == arrival.index) {
                    if (path.from != arrival.from || arrival.control)
                        path.from = nullptr;
                    else if (!path.previous.sameLanes(arrival.previous, {bits.lo, end}))
                        path.previous = {-1, false};
                }
            }
            if (std::ranges::none_of(it->second.paths,
                                     [&](const Arrival& path) { return path.index == arrival.index; })) {
                it->second.paths.push_back(arrival);
                fresh(Bits{bits.lo, end});
            }
            bits.lo = end;
            ++it;
        }
    }
}

// A repeated write usually reaches every word. Keep one column map for
// contiguous words with identical histories. A fixed write splits only
// the affected bands, so it cannot meet a path in a different row.
struct MemoryArrivals {
    std::map<int, Arrivals> rows;

    auto split(int row) {
        auto it = rows.lower_bound(row);
        if (it != rows.end() && it->first == row)
            return it;
        if (it == rows.begin())
            return rows.try_emplace(it, row);
        return rows.emplace_hint(it, row, std::prev(it)->second);
    }

    void visit(int width, int depth, RowRange reached, Arrival arrival, auto&& fresh, auto&& join) {
        auto band = [&](int start, int count, Bits columns, Arrival input) {
            const auto stop = split(start + count);
            for (auto it = split(start); it != stop; ++it) {
                const int base = it->first * width;
                const int copies = std::next(it)->first - it->first;
                visitBits(
                    it->second, columns, input,
                    [&](Bits bits) {
                        fresh(Bits{bits.lo + base, bits.hi + base, width, copies}, input.capture.shifted(-base));
                    },
                    [&](Arrival a, Arrival b, Bits bits) {
                        join(a.shifted(-base), b.shifted(-base), Bits{bits.lo + base, bits.hi + base});
                    });
            }
        };
        if (reached.count > 1) {
            band(0, depth, {reached.lo, reached.hi}, arrival);
            return;
        }
        RowRange{0, width, width, depth}.clip(reached.lo, reached.hi, [&](RowRange hit, int column) {
            const Bits columns{column, column + (hit.hi - hit.lo)};
            // A flat positional copy can name distinct launch bits in
            // each word. A single guard or reduction can share the map.
            if (arrival.previous.positional || arrival.capture.positional) {
                for (int i = 0; i < hit.count; ++i) {
                    const int row = hit.lo / width + i;
                    band(row, 1, columns, arrival.shifted(row * width));
                }
            } else {
                band(hit.lo / width, hit.count, columns, arrival);
            }
        });
    }
};

} // namespace

std::vector<CrossingReport> SyncVerifier::detectBitReconvergence() {
    std::vector<CrossingReport> reductions;
    std::deque<Stage> stages;
    std::unordered_map<const FFNode*, int> firstLane;
    std::unordered_map<std::string, std::vector<size_t>> cellInputs;
    std::vector<bool> joined(crossings_.size()), incomplete(crossings_.size());
    // A named SGDC domain normally shares one set of arrivals. A pairwise
    // exception must not bridge two asynchronous clocks via a third.
    using Pair = std::pair<const ClockDomain*, const ClockDomain*>;
    std::unordered_map<const ClockDomain*, std::vector<Pair>> peers;
    if (clock_db_) {
        std::map<std::string, std::vector<const ClockDomain*>> named;
        for (const auto& d : clock_db_->domains) {
            if (d->source && !d->source->sgdc_domain.empty())
                named[d->source->sgdc_domain].push_back(d.get());
        }
        for (const auto& [name, domains] : named) {
            if (domains.size() < 2)
                continue;
            bool compatible = true;
            for (size_t i = 0; i < domains.size(); ++i) {
                for (size_t j = i + 1; j < domains.size(); ++j) {
                    const auto [a, b] = Pair{domains[i], domains[j]};
                    if (sameCaptureDomain(a, b)) {
                        peers[a].emplace_back(a, b);
                        peers[b].emplace_back(a, b);
                    } else
                        compatible = false;
                }
            }
            if (compatible) {
                for (const auto* d : domains)
                    peers[d] = {{domains.front(), domains.front()}};
            }
        }
    }
    auto forDomain = [&](const ClockDomain* domain, auto&& record) {
        const auto it = peers.find(domain);
        if (it == peers.end())
            record(Pair{domain, domain});
        else
            for (auto pair : it->second)
                record(pair);
    };
    std::map<std::pair<const FFNode*, Pair>, SourceGroup> groups;
    auto unknown = [&](size_t index) {
        if (!incomplete[index])
            crossings_[index].rationale += " Incomplete reconvergence analysis: unresolved bit mapping.";
        incomplete[index] = true;
    };
    // `ff` takes in a crossing at `bits`. Only the last stage of a counted shift register is read.
    // Of any other, follow() takes the routes from stage to stage, which a loop or an array does not have.
    auto enter = [&](const FFNode& ff, Bits bits, size_t index, int depth, Capture lanes) {
        if (!ff.shift_stages) {
            stages.push_back({&ff, bits, index, depth, lanes});
            const auto vague = [](const BitRoute& own) { return !own.positional; };
            if (ff.self_shift && (ff.own_routes.empty() || std::ranges::any_of(ff.own_routes, vague)))
                unknown(index);
            return;
        }
        depth += ff.shift_stages - 1;
        const int moved = (ff.shift_stages - 1) * ff.shift_step; // 0 if the stages lie at no one distance
        if (!moved || bits.hi - bits.lo > std::abs(ff.shift_step))
            stages.push_back({&ff, {0, ff.bitSpan()}, index, depth, {-1, false}});
        else
            stages.push_back({&ff,
                              {bits.lo + moved, bits.hi + moved},
                              index,
                              depth,
                              {lanes.offset - (lanes.positional ? moved : 0), lanes.positional}});
    };
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        const bool cell = c.sync_type == SyncType::SyncCell;
        if ((!cell && !isFlopChainSync(c.sync_type)) || !c.source_domain || !c.dest_domain || c.relationship == "gated")
            continue;
        const auto* edge = findEdge(c.source_signal, c.dest_signal);
        if (cell) {
            // A trusted cell does not establish an input bit mapping. We can
            // still follow a visible scalar output copied inside that cell.
            const auto* instance = enclosingSyncCell(c);
            if (!instance || !edge || !edge->dest || edge->dest->width != 1 || edge->dest->self_shift)
                continue;
            const auto out = edges_from_.find(edge->dest);
            if (out == edges_from_.end())
                continue;
            const auto start = stages.size();
            for (const auto* copy : out->second) {
                if (!isSyncCopy(*copy, c.source_domain) || !copy->dest->hier_path.starts_with(instance->path + "."))
                    continue;
                for (const auto& route : copy->bit_routes) {
                    const auto bits = project({0, 1}, route);
                    if (!route.control && bits.lo < bits.hi)
                        stages.push_back({copy->dest, bits, i, 2, {0, false}});
                }
            }
            if (stages.size() != start)
                cellInputs[c.dest_signal].push_back(i);
            continue;
        }
        if (!edge || edge->bit_routes.empty()) {
            unknown(i);
            continue;
        }
        const auto* first = edge->dest;
        if (first->self_shift) {
            c.parallel_capture |=
                first->shift_stages ? first->bitSpan() > first->shift_stages : std::abs(first->shift_step) > 1;
            // The lanes of the first stage are independent, whichever of the others are read.
            for (const auto& input : edge->bit_routes) {
                enter(*first, {input.dst_lo, input.dst_hi}, i, 1, {});
                if (!input.control && !edge->has_comb_logic)
                    forDomain(c.dest_domain, [&](Pair pair) {
                        groups[{edge->source, pair}].record(
                            i, {input.src_lo, input.src_hi},
                            input.positional || input.broadcast ? input.dst_lo - input.src_lo : 0,
                            input.broadcast ? input.dst_hi - input.dst_lo : 1);
                    });
            }
            continue;
        }
        const auto out = edges_from_.find(first);
        if (out == edges_from_.end()) {
            unknown(i);
            continue;
        }
        const auto count = stages.size();
        const auto* inverter = invertingStage(edge);
        for (const auto* capture : out->second) {
            const bool whole =
                capture == inverter || (isSyncCopy(*capture, c.source_domain) && !sharesDestBits(*capture));
            const auto direct = whole ? std::nullopt : directStageBit(*capture, edge);
            if (!whole && !direct)
                continue;
            const auto copies = direct ? std::span(&*direct, 1) : std::span(capture->bit_routes);
            const auto* second = capture->dest;
            for (const auto& input : edge->bit_routes) {
                if (input.control)
                    continue;
                for (const auto& copy : copies) {
                    const auto bits = project({input.dst_lo, input.dst_hi}, copy);
                    if (copy.control || bits.lo >= bits.hi)
                        continue;
                    Bits middle{std::max(input.dst_lo, copy.src_lo), std::min(input.dst_hi, copy.src_hi)};
                    if (first->width > 1) {
                        // Padding and unused bits never reach a second capture.
                        const auto lane = firstLane.try_emplace(first, middle.lo).first->second;
                        c.parallel_capture |= lane != middle.lo || middle.hi - middle.lo > 1;
                    }
                    enter(*second, bits, i, 2, Capture{}.through(middle, copy));
                    if (edge->has_comb_logic)
                        continue;
                    // A wider first stage may have bits that never reach the
                    // second. Count only the lanes that the chain captures.
                    Bits source{input.src_lo, input.src_hi};
                    if (input.positional) {
                        source.lo += middle.lo - input.dst_lo;
                        source.hi -= input.dst_hi - middle.hi;
                    }
                    forDomain(c.dest_domain, [&](Pair pair) {
                        const auto offset = input.broadcast    ? middle.lo - input.src_lo
                                            : input.positional ? input.dst_lo - input.src_lo
                                                               : 0;
                        groups[{edge->source, pair}].record(
                            i, source, offset, input.broadcast && copy.positional ? middle.hi - middle.lo : 1);
                    });
                    if (edge->source->width > 1)
                        c.rationale += " " + c.source_signal + source.label() + " -> " + c.dest_signal +
                                       middle.label() + " -> " + second->hier_path + bits.label() + ".";
                }
            }
        }
        if (stages.size() == count)
            unknown(i);
    }

    auto flag = [&](CrossingReport& c, const std::string& rule, const std::string& action) {
        if (!c.rule.empty() && c.rule != "Ac_cdc01")
            return;
        c.rule = rule;
        c.category = ViolationCategory::Caution;
        c.severity = Severity::Medium;
        c.id = "CAUTION-" + std::to_string(++caution_counter_);
        c.recommendation = "[" + rule + "] " + action;
    };

    // Account for each distinct bit synchronized from a source register
    // into this domain. A single selected bit is not a wide crossing.
    std::vector<bool> duplicated(crossings_.size()), bus(crossings_.size());
    for (const auto& [key, group] : groups) {
        const auto* source = key.first;
        const auto& [events, indices] = group;
        std::map<SourceGroup::Lane, int> active;
        int width = 0;
        for (auto it = events.begin(); it != events.end() && std::next(it) != events.end(); ++it) {
            for (auto [lane, start] : it->second) {
                active[lane] += start ? 1 : -1;
                if (active[lane] == 0)
                    active.erase(lane);
            }
            Bits bits{it->first, std::next(it)->first};
            if (!active.empty())
                width += bits.hi - bits.lo;
            const auto chains = SourceGroup::chains(active);
            if (chains < 2)
                continue;
            for (const auto& [lane, count] : active) {
                const auto index = lane.index;
                if (duplicated[index])
                    continue;
                duplicated[index] = true;
                auto& c = crossings_[index];
                c.rationale += " Independent synchronizers duplicate=" + c.source_signal + bits.label() +
                               " chains=" + std::to_string(chains) + ".";
                flag(c, "Ac_cdc03", "Share one synchronizer output for this source bit in the receiving domain.");
            }
        }
        if (width < 2)
            continue;
        const bool gray = isGrayCounter(*source);
        const auto slots = gray || source->twisted_ring ? 0 : grayRingSize(*source);
        for (auto index : indices) {
            if (bus[index])
                continue;
            bus[index] = true;
            auto& c = crossings_[index];
            c.rationale += " bus=" + c.source_signal + " chains=" + std::to_string(indices.size()) + ".";
            if (gray || source->twisted_ring) {
                c.rationale += gray ? " Structural encoding=gray." : " Structural encoding=johnson.";
                continue;
            }
            if (slots) {
                if (extended_checks_) // the default bus pass records this evidence separately
                    c.rationale += " Single-bit cycle after reset, gray_ring=" + std::to_string(slots) + ".";
                continue;
            }
            flag(c, "Ac_cdc04",
                 "Verify coherent bus transfer. Independent bit synchronizers can resolve on different cycles.");
        }
    }

    ReadSelections selections;
    auto reportJoin = [&](Arrival a, Arrival b, const std::string& sink, Bits bits, const FFNode* next = nullptr) {
        if (joined[a.index] && joined[b.index])
            return;
        if (crossings_[a.index].dest_signal > crossings_[b.index].dest_signal)
            std::swap(a, b);
        const auto& left = crossings_[a.index];
        const auto& right = crossings_[b.index];
        if (a.index == b.index && a.depth != b.depth) {
            // A single packed synchronizer can feed two different pipeline
            // stages. Compare known lanes without following feedback again.
            if (!bus[a.index] || left.rule == "Ac_cdc04" || !findEdge(left.source_signal, left.dest_signal))
                return;
            for (auto* path : {&a, &b}) {
                if (path->capture.positional)
                    path->capture = {path->capture.offset + bits.lo, false};
                if (path->capture.offset < 0)
                    return;
            }
            const auto& source = *ff_by_path_.at(left.source_signal);
            if (!source.twisted_ring && !isGrayCounter(source) && !grayRingSize(source))
                return;
        }
        // Multiple launch flops can drive a single synchronizer through logic.
        if (left.dest_signal == right.dest_signal && a.capture.sameLanes(b.capture, bits))
            return;
        // Reconvergence is the loss of coherence signals had in a common
        // launch domain: separate synchronizers can present a combination
        // that never existed there. Arrivals launched from asynchronous
        // domains never had coherence to lose, so their join is ordinary
        // receiving-domain logic. Related (divided/same-source) and
        // exclusive launch clocks keep the finding: a phase relation or a
        // mux selection is still a coherence the skew can break. The join
        // is not marked joined, so a later same-launch-domain join of
        // either arrival still reports.
        if (left.source_signal != right.source_signal && left.source_domain && right.source_domain &&
            !left.source_domain->isSameDomain(*right.source_domain) &&
            !sameCaptureDomain(left.source_domain, right.source_domain)) {
            const auto relationship =
                clock_db_ ? clock_db_->relationshipBetween(left.source_domain, right.source_domain) : std::nullopt;
            if (!relationship || *relationship == DomainRelationship::Type::Asynchronous)
                return;
        }
        // Equal latency can preserve a single-bit-change encoding across
        // lanes. Two independent copies of one lane can still disagree.
        if (a.depth == b.depth && left.source_signal == right.source_signal && left.rule != "Ac_cdc03" &&
            right.rule != "Ac_cdc03") {
            const auto& source = *ff_by_path_.at(left.source_signal);
            if (source.twisted_ring || isGrayCounter(source) || grayRingSize(source))
                return;
        }
        if (left.source_signal != right.source_signal && selections.excludes(a, b, next, bits))
            return;
        std::string op(a.op.empty() ? b.op : a.op);
        if (op.empty())
            op = a.control || b.control ? "control" : "data";
        auto witness = [&](Arrival arrival) {
            const auto& c = crossings_[arrival.index];
            if (a.index != b.index)
                return c.dest_signal;
            const auto& ff = *findEdge(c.source_signal, c.dest_signal)->dest;
            const auto* type = ff.variable && ff.parts.empty() ? &ff.variable->getType() : nullptr;
            while (type && type->isUnpackedArray())
                type = type->getArrayElementType();
            // The model has the fields of an unpacked struct in the other order.
            return c.dest_signal + (type && type->isIntegral()
                                        ? BitModel::selectOf(*ff.variable, arrival.capture.offset)
                                        : "[" + std::to_string(arrival.capture.offset) + "]");
        };
        const std::string evidence =
            " Independent synchronizers " + witness(a) + " (" + left.source_domain->canonical_name + ") and " +
            witness(b) + " (" + right.source_domain->canonical_name + ") share join=" + sink + bits.label() +
            " op=" + op + " roles=" + (a.control ? "control" : "data") + "," + (b.control ? "control" : "data") +
            " depths=" + std::to_string(a.depth) + "," + std::to_string(b.depth) + ".";
        // Preserve the bus finding on the original transfer. Its join
        // is a second site at the reduction, with no new sampling edge.
        if (a.index == b.index) {
            joined[a.index] = true;
            auto& hit = reductions.emplace_back();
            hit.source_signal = left.dest_signal;
            hit.dest_signal = sink;
            hit.source_domain = left.dest_domain;
            hit.relationship = "not_applicable";
            hit.rationale = evidence.substr(1);
            hit.path = {witness(a), witness(b), sink};
            flag(hit, "Ac_cdc03", "Verify coherent capture at the reduction of synchronized lanes.");
            return;
        }
        for (auto index : {a.index, b.index}) {
            if (joined[index])
                continue;
            joined[index] = true;
            auto& c = crossings_[index];
            c.rationale += evidence;
            flag(c, "Ac_cdc03", "Verify coherent capture when independent synchronizers reconverge.");
            if (const auto it = cellInputs.find(c.dest_signal); it != cellInputs.end()) {
                for (auto peer : it->second) {
                    if (!joined[peer]) {
                        joined[peer] = true;
                        auto& other = crossings_[peer];
                        other.rationale += " Same scalar cell output shares join=" + sink + bits.label() + ".";
                        flag(other, "Ac_cdc03", "Verify coherent capture when independent synchronizers reconverge.");
                    }
                }
            }
        }
    };

    std::unordered_map<const FFNode*, Arrivals> arrivals;
    std::unordered_map<const FFNode*, MemoryArrivals> memories;
    std::map<std::pair<Pair, std::string>, Arrivals> ports;
    std::vector<bool> controls(crossings_.size());
    while (!stages.empty()) {
        const auto [ff, source, index, depth, origin] = stages.front();
        stages.pop_front();
        auto advance = [&](Arrivals& prior, const BitRoute& route, const std::string& sink, std::string_view op,
                           const FFNode* next, Bits bits, Capture capture) {
            const auto target = RowRange::destination(route, bits.lo, bits.hi);
            const Bits reached{target.lo, target.hi};
            if (route.control && !controls[index]) {
                crossings_[index].rationale += " Downstream control-use=" + sink + reached.label() + ".";
                controls[index] = true;
            }
            // A reduction can join two lanes in a single route. Keep
            // the exact first-stage offsets before projection loses them.
            const auto& row = crossings_[index];
            if (extended_checks_ && capture.positional && !route.positional && !route.word_aligned && !route.control &&
                reached.hi == reached.lo + 1 &&
                (op == "^" || op == "|" || op == "&" || op == "~^" || op == "~|" || op == "~&") &&
                row.rule == "Ac_cdc04" && row.dest_domain && row.dest_domain->source &&
                row.dest_domain->source->declaration == ClockSource::Declaration::Sgdc) {
                const auto lo = std::max(bits.lo, route.src_lo);
                if (std::min(bits.hi, route.src_hi) - lo >= 2) {
                    const auto lane = lo + capture.offset;
                    reportJoin({index, depth, op, false, {lane, false}}, {index, depth, op, false, {lane + 1, false}},
                               sink, reached);
                }
            }
            const Arrival incoming{
                index, depth, op, route.control, capture.through(bits, route), ff, Capture{}.through(bits, route)};
            auto enterNext = [&](Bits fresh, Capture lanes) {
                if (next)
                    enter(*next, fresh, index, depth + 1, lanes);
            };
            auto join = [&](Arrival a, Arrival b, Bits overlap) { reportJoin(a, b, sink, overlap, next); };
            if (next && next->storage_depth > 1 && next->parts.empty() && next->bitSpan() >= next->storage_depth &&
                next->bitSpan() % next->storage_depth == 0) {
                memories[next].visit(next->bitSpan() / next->storage_depth, next->storage_depth, target, incoming,
                                     enterNext, join);
            } else {
                visitBits(prior, reached, incoming, [&](Bits fresh) { enterNext(fresh, incoming.capture); }, join);
            }
        };
        auto follow = [&](Arrivals& prior, const BitRoute& route, const std::string& sink, std::string_view op,
                          const FFNode* next) {
            if (route.source_stride) {
                // Columns repeat across a band of written rows. A masked
                // address can skip the band's first row or miss it entirely.
                int delta = 0;
                if (source.count > 1 && source.stride && route.source_stride >= source.stride) {
                    const int start = source.lo / source.stride;
                    const int first = route.src_lo / source.stride;
                    const int step = route.source_stride / source.stride;
                    int skip = first - start;
                    if (skip < 0)
                        skip = (skip % step + step) % step;
                    if (skip >= source.count)
                        return;
                    delta = skip * source.stride;
                }
                RowRange::source(route).clip(source.lo + delta, source.hi + delta, [&](RowRange part, int offset) {
                    auto read = route;
                    read.src_lo = part.lo - offset;
                    read.src_hi = read.src_lo + route.sourceColumns();
                    read.source_stride = 0;
                    advance(prior, read, sink, op, next, {part.lo, part.hi}, origin.shifted(-delta));
                });
                return;
            }
            const RowRange range{source.lo, source.hi, source.stride, source.count};
            range.clip(route.src_lo, route.src_hi, [&](RowRange part, int offset) {
                // A reduction reads the same columns from every matching
                // word. Positional copies keep their individual offsets.
                const int copies = route.positional || route.word_aligned ? part.count : 1;
                for (int i = 0; i < copies; ++i) {
                    const Bits bits{part.lo + i * part.stride, part.hi + i * part.stride};
                    advance(prior, route, sink, op, next, bits, origin.shifted(source.lo + offset - bits.lo));
                }
            });
        };
        if (auto port = outputs_.find(ff); port != outputs_.end()) {
            for (const auto* route : port->second) {
                forDomain(ff->domain, [&](Pair pair) {
                    follow(ports[{pair, route->port}], route->bits, route->port, route->operation, nullptr);
                });
            }
        }
        if (!ff->shift_stages) { // no edge shows what a flop takes from itself
            for (const auto& own : ff->own_routes)
                if (own.positional || !ff->self_shift) // a loop gives a shift every bit
                    follow(arrivals[ff], own, ff->hier_path, "", ff);
            for (const auto& own : ff->own_controls)
                follow(arrivals[ff], own, ff->hier_path, "", ff);
        }
        const auto out = edges_from_.find(ff);
        if (out == edges_from_.end())
            continue;
        for (const auto* edge : out->second) {
            const auto* next = edge->dest;
            if (!next || !sameCaptureDomain(next->domain, ff->domain) ||
                !sameCaptureDomain(next->domain, crossings_[index].dest_domain))
                continue;
            if (edge->bit_routes.empty())
                unknown(index);
            for (const auto& route : edge->bit_routes)
                follow(arrivals[next], route, next->hier_path, edge->operation, next);
        }
    }
    return reductions;
}

} // namespace sv_cdccheck
