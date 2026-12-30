#include "hold_search.h"

#include "bdd.h"
#include "hold_waveform.h"

#include "slang/ast/symbols/ValueSymbol.h"
#include "slang/util/FlatMap.h"

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <compare>
#include <iterator>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace sv_cdccheck {
namespace {

// Limits are counts, so that a verdict never depends on the speed of the machine.
constexpr size_t MaxWordNodes = size_t(1) << 16;  // for several bits at once
constexpr size_t MaxMaskNodes = size_t(1) << 12;  // to check mutually exclusive paths before a temporal search
constexpr size_t MaxGuardSteps = size_t(1) << 16; // for the single-edge check after an inconclusive search
constexpr size_t MaxGarbage = size_t(1) << 13;    // before the intermediate results are dropped
constexpr size_t MinDelay = 16;                   // shorter runs cost less to refine directly
constexpr size_t MaxDelayCone = 1024;             // bound speculative register expansion before checking the encoding
// Constants in an inductive proof occupy one map entry each. They do not
// become dimensions in the temporal search or its encoded traces.
constexpr size_t MaxInvariantBits = 512;
constexpr size_t MaxTracked = 96;                   // register bits after encoding delays
constexpr size_t MaxVariables = size_t(1) << 13;    // the diagrams recurse once for each
constexpr size_t MaxRetryItems = 1 << 16;           // queued triples and their input assignments
constexpr size_t MaxStartupSteps = size_t(1) << 16; // at most this many steps reserved for the startup trace
constexpr size_t MaxResetReads = 128;               // registers that one without a reset can take its start value from
constexpr size_t MaxResetProbe = size_t(1) << 14;   // steps for a local reset check before ordinary settlement
constexpr size_t MaxProbeFlops = 32;                // two bits per flop in a 64-bit mask
constexpr size_t MaxStages = 1000;                  // flops from an input to a register that only follows it
constexpr size_t MaxOrderNodes = 2048;              // bound the optional BDD ordering pass on a wide load
constexpr size_t MaxGateNodes = size_t(1) << 12;    // of the decision diagram of a clock or what opens its gate
constexpr size_t MaxGateReads = 32;                 // signals that decide when a clock runs or its gate opens
constexpr size_t MaxGateSteps = 1024;               // clock edges until that happens

constexpr const char* NoTrace =
    "The payload seems to change too late, but no order of clock edges that shows it was found.";

// ── Search ──────────────────────────────────────────────────────────────────

class Search {
    using Held = std::map<uint32_t, bool>; // nodes that keep one value

public:
    Search(BitModel& model, const HoldQuery& query, HoldInputs& inputs)
        : model_(model), g_(model.graph), query_(query), inputs_(inputs),
          effort_{query.effort, query.effort < query.max_steps} {
        auto isEndpoint = [&](Bit bit) {
            const Bit base = bit & ~Bit(1);
            return contains(query_.payload, base) || contains(query_.capture, base);
        };
        for (size_t i = 0; i < query_.declared_resets.size(); ++i) {
            const auto& r = query_.declared_resets[i];
            if (BitGraph::isConstant(r.bit) || isInput(r.bit) || isEndpoint(r.bit))
                continue;
            const uint32_t node = r.bit >> 1;
            const bool activeVal = r.active_high != bool(r.bit & 1);
            if (!internal_reset_active_.contains(node)) {
                internal_reset_active_.emplace(node, activeVal);
                internal_reset_inactive_.emplace(node, !activeVal);
                internal_reset_index_.emplace(node, i);
            }
        }
        std::unordered_set<uint32_t> conflictedCases;
        for (size_t i = 0; i < query_.case_assumptions.size(); ++i) {
            const auto& c = query_.case_assumptions[i];
            if (BitGraph::isConstant(c.bit) || isEndpoint(c.bit))
                continue;
            const uint32_t node = c.bit >> 1;
            const bool val = c.high != bool(c.bit & 1);
            const auto [it, added] = case_nodes_.try_emplace(node, val);
            if (added) {
                case_node_index_.emplace(node, i);
            } else if (it->second != val) {
                conflictedCases.insert(node);
            }
        }
        for (const uint32_t node : conflictedCases) {
            case_nodes_.erase(node);
            case_node_index_.erase(node);
        }
    }

    const HoldQuery::DeclaredReset* declaredReset(Bit reset) const {
        if (contains(query_.payload, reset & ~Bit(1)) || contains(query_.capture, reset & ~Bit(1)))
            return {};
        const HoldQuery::DeclaredReset* declaration = nullptr;
        for (const auto& r : query_.declared_resets) {
            if ((r.bit >> 1) != (reset >> 1))
                continue;
            if (r.synchronous || (r.bit ^ Bit(!r.active_high)) != reset)
                return {};
            declaration = &r;
        }
        return declaration;
    }

    std::optional<HoldCheck> sourceInvariant() {
        // The constructor removes conflicting assignments and both endpoints.
        // Only independent inputs and state bits can constrain the sender.
        std::erase_if(case_nodes_, [&](const auto& item) {
            const Bit x = item.first << 1;
            return !isRegister(x) && !isInput(x);
        });
        if (query_.payload.empty())
            return {};
        const HoldQuery::DeclaredReset* inactive = nullptr;
        Held mode = case_nodes_;
        bool usedCases = false;
        std::unordered_map<Bit, std::optional<bool>> selects;
        for (Bit bit : query_.payload) {
            if (!isRegister(bit) || !canTrack(bit))
                return {};
            const auto& clock = model_.clocking(bit);
            for (Bit ctrl : clock.controls) {
                if (ctrl == BitGraph::False)
                    continue;
                if (auto level = case_nodes_.find(ctrl >> 1); level != case_nodes_.end()) {
                    if (level->second != bool(ctrl & 1))
                        return {};
                    usedCases = true;
                    continue;
                }
                const auto* r = declaredReset(ctrl);
                if (!r || (inactive && inactive != r))
                    return {};
                inactive = r;
                mode.emplace(ctrl >> 1, bool(ctrl & 1));
            }
            Bit d = model_.ungated(bit);
            if (d == bit)
                continue;
            if (mode.empty())
                return {};
            usedCases = true;
            // The same write enable can feed thousands of lanes. Cache
            // only selectors evaluated without assuming any payload value.
            while (d != bit && !mode.contains(d >> 1)) {
                const auto& n = g_.node(d);
                if (n.kind != BitGraph::Kind::And && n.kind != BitGraph::Kind::Mux)
                    break;
                effort_.spend(1);
                // Reset-to-zero and reset-to-one muxes reduce to an AND
                // with a possibly complemented output. Peel the inactive
                // control so the write selector cache still serves wide banks.
                if (n.kind == BitGraph::Kind::And) {
                    auto high = [&](Bit x) {
                        const auto it = mode.find(x >> 1);
                        return it != mode.end() && it->second != bool(x & 1);
                    };
                    if (high(n.a))
                        d = n.b ^ (d & 1);
                    else if (high(n.b))
                        d = n.a ^ (d & 1);
                    else
                        break;
                    continue;
                }
                auto [it, added] = selects.try_emplace(n.a);
                if (added)
                    it->second = constantOf(n.a, mode, {});
                if (!it->second)
                    break;
                d = (*it->second ? n.b : n.c) ^ (d & 1);
            }
            if (d == bit)
                continue;
            // For each present value the next bit must agree, even with
            // every other payload bit and all unspecified inputs unknown.
            if (constantOf(d, mode, {{bit, false}}) != false || constantOf(d, mode, {{bit, true}}) != true)
                return {};
        }
        HoldCheck check;
        check.status = HoldCheck::Status::Proven;
        check.source_invariant = true;
        check.reason = "All bits of " + nameOf(query_.payload) +
                       " retain any initial value throughout the declared SGDC mode. "
                       "Check mode entry, exit and receiver synchronization separately.";
        if (query_.capture.empty())
            check.reason += " The receiver could not be modeled.";
        if (inactive)
            check.assumptions.push_back("SGDC reset " + inactive->name + " stays inactive throughout the interval.");
        if (usedCases)
            recordCases(check);
        return check;
    }

    void recordCases(HoldCheck& check) const {
        for (const auto& [node, level] : case_nodes_) {
            const auto& c = query_.case_assumptions[case_node_index_.at(node)];
            check.assumptions.push_back("SGDC set_case_analysis fixes " + c.name + " to " + (c.high ? "1" : "0") + ".");
        }
    }

    // A case assignment can hide a bypass around reset or make a
    // data-dependent asynchronous load look constant. Check both in the
    // original graph. Node numbers never cross the two graphs.
    bool originalLoad(Bit bit, const HoldQuery::DeclaredReset* declaration, bool value) {
        // A delayed initial assignment can overwrite the reset value
        // between clock edges, even if every D input preserves it.
        if (model_.startsLate(bit))
            return false;
        if (!query_.original_model)
            return true;
        const auto& leaf = g_.leafOf(bit);
        auto& raw = query_.original_model();
        const auto word = raw.value(*leaf.symbol);
        if (leaf.bit >= word.size() || raw.graph.node(word[leaf.bit]).kind != BitGraph::Kind::Register)
            return false;
        const Bit reg = word[leaf.bit];
        const auto& clock = raw.clocking(reg);
        if (clock.problem || clock.controls.size() != 1)
            return false;
        const Bit ctrl = clock.controls.front();
        if (BitGraph::isConstant(ctrl))
            return false;
        if (declaration) {
            const auto& reset = query_.original_reset(declaration->name);
            if (!contains(reset, ctrl ^ Bit(!declaration->active_high)))
                return false;
        }
        return constantOf(raw.ungated(reg), {{ctrl >> 1, !(ctrl & 1)}}, {}, &raw.graph) == value;
    }

    std::optional<HoldCheck> heldReset() {
        if (query_.payload.empty())
            return {};
        for (const Bit bit : query_.payload) {
            if (!isRegister(bit))
                return {};
            const auto& clock = model_.clocking(bit);
            if (clock.problem || clock.controls.size() != 1 || clock.controls.front() != BitGraph::True ||
                !BitGraph::isConstant(model_.ungated(bit)) || !originalLoad(bit, nullptr, bool(model_.ungated(bit))))
                return {};
        }
        HoldCheck check;
        check.status = HoldCheck::Status::Proven;
        check.reset_held = true;
        check.reason = nameOf(query_.payload) + " is held in asynchronous reset with a constant load on every bit.";
        check.assumptions.push_back(
            "The asynchronous reset has taken effect and stays asserted throughout the interval.");
        return check;
    }

    // Establish a single feasible assertion in the original graph. A
    // derived control may release independently or assert again later.
    struct ResetCause {
        const HoldQuery::DeclaredReset* root;
        Held assertion;
    };

    std::optional<HoldCheck> derivedReset() {
        if (query_.payload.empty() || !isRegister(query_.payload.front()))
            return {};
        const auto& clock = model_.clocking(query_.payload.front());
        if (clock.problem || clock.controls.size() != 1 || BitGraph::isConstant(clock.controls.front()))
            return {};
        return derivedResetFor(clock.controls.front());
    }

    std::optional<HoldCheck> derivedResetFor(Bit control, std::optional<Bit> request = {}) {
        const auto requested = case_nodes_;
        std::erase_if(case_nodes_, [&](const auto& item) { return !isInput(item.first << 1); });
        for (const auto& reset : query_.declared_resets) {
            const Bit pin = reset.bit;
            if ((!isInput(pin) && !isRegister(pin)) || requested.contains(pin >> 1) ||
                declaredReset(pin ^ Bit(!reset.active_high)) != &reset ||
                constantOf(control, {{pin >> 1, reset.active_high != bool(pin & 1)}}, {}) != true)
                continue;
            ResetCause cause{&reset, {}};
            if (query_.original_model) {
                auto& raw = query_.original_model();
                const auto& leaf = g_.leafOf(pin);
                const auto word = raw.value(*leaf.symbol);
                if (leaf.bit >= word.size())
                    continue;
                const Bit before = word[leaf.bit];
                if (raw.graph.node(before).kind != g_.node(pin).kind)
                    continue;
                cause.assertion = query_.original_inputs();
                if (!cause.assertion.emplace(before >> 1, reset.active_high != bool((pin ^ before) & 1)).second)
                    continue;
                const auto& original = query_.original_reset(reset.name);
                if (original.size() != 1 ||
                    constantOf(original.front(), cause.assertion, {}, &raw.graph) != reset.active_high)
                    continue;
                // A pulse on the declared net must imply a pulse on the
                // chosen pin even before internal mode constraints hold.
                auto released = cause.assertion;
                released.at(before >> 1) ^= true;
                if (constantOf(original.front(), released, {}, &raw.graph) != !reset.active_high)
                    continue;
            } else {
                cause.assertion.emplace(pin >> 1, reset.active_high != bool(pin & 1));
            }
            bool clipped = false;
            return jointResetInvariant({}, MaxInvariantBits, clipped, &cause, false, request);
        }
        return {};
    }

    bool assertedBy(Bit bit, const ResetCause& cause) {
        const auto& leaf = g_.leafOf(bit);
        auto& raw = query_.original_model ? query_.original_model() : model_;
        const auto word = raw.value(*leaf.symbol);
        if (leaf.bit >= word.size() || raw.graph.node(word[leaf.bit]).kind != BitGraph::Kind::Register)
            return false;
        const auto& clock = raw.clocking(word[leaf.bit]);
        return !clock.problem && clock.controls.size() == 1 &&
               constantOf(clock.controls.front(), cause.assertion, {}, &raw.graph) == true;
    }

    // A mode level can make two clock nets identical after an
    // extra edge on one of them. Match the original events too.
    const BitModel::Clocking* originalClock(Bit x) {
        if (!query_.original_model)
            return &model_.clocking(x);
        auto& raw = query_.original_model();
        const auto& leaf = g_.leafOf(x);
        const auto word = raw.value(*leaf.symbol);
        if (leaf.bit >= word.size() || raw.graph.node(word[leaf.bit]).kind != BitGraph::Kind::Register)
            return nullptr;
        return &raw.clocking(word[leaf.bit]);
    }

    // A common source gate may suppress the entire transition. Different
    // gates could let a controller advance without the sender or its peer.
    bool sameTicks(Bit x, Bit y, bool sameReset = true) {
        const auto match = [&](const auto& a, const auto& b) {
            return !a.problem && !b.problem && a.edge == b.edge && a.gate == b.gate && a.latches == b.latches &&
                   a.runs == BitGraph::True && b.runs == BitGraph::True && (!sameReset || a.controls == b.controls);
        };
        if (!match(model_.clocking(x), model_.clocking(y)))
            return false;
        const auto* a = originalClock(x);
        const auto* b = originalClock(y);
        return a && b && match(*a, *b);
    }

    // A filter can stay inactive even though the pipeline feeding it
    // changes after reset. Replay only the discarded hypotheses that
    // advance together. Other states are free unless still inductive.
    bool startupHolds(Bit bit, const Held& running, const std::unordered_map<Bit, bool>& known,
                      const std::map<Bit, bool>& dropped) {
        if (dropped.empty() || dropped.size() > MaxTracked)
            return false;
        auto state = known;
        Word group;
        for (const auto [x, value] : dropped) {
            if (!sameTicks(bit, x))
                continue;
            state.emplace(x, value);
            group.push_back(x);
        }
        if (group.empty())
            return false;
        constexpr unsigned prefix = 8;
        for (unsigned tick = 0; tick < 2 * prefix; ++tick) {
            if (constantOf(model_.ungated(bit), running, state) != known.at(bit))
                return false;
            auto next = known;
            for (Bit x : group) {
                // After the prefix, forget changing bits permanently.
                // A free-running counter need not settle with the filter.
                const auto v = constantOf(model_.ungated(x), running, state);
                if (v && (tick < prefix || (state.contains(x) && state.at(x) == *v)))
                    next.emplace(x, *v);
            }
            // A finite prefix alone is insufficient. The last ternary
            // state must cover every successor, including unknown inputs.
            if (next == state)
                return true;
            state.swap(next);
        }
        return false;
    }

    // Start from actual reset values. A register can support a cyclic
    // proof only if its own update preserves that value on every edge.
    // Drop failed hypotheses and recheck all remaining dependencies.
    std::optional<HoldCheck> jointResetInvariant(const Held& requested, size_t limit, bool& clipped,
                                                 const ResetCause* cause = nullptr, bool startup = false,
                                                 std::optional<Bit> request = {}) {
        std::map<Bit, bool> dropped;
        std::map<Bit, Bit> controls;
        std::unordered_set<Bit> tried;
        std::unordered_map<Bit, bool> known;
        auto include = [&](Bit bit) {
            if (!tried.insert(bit).second || !isRegister(bit) || case_nodes_.contains(bit >> 1))
                return false;
            const auto& clock = model_.clocking(bit);
            if (clock.problem || clock.controls.size() != 1)
                return false;
            const Bit ctrl = clock.controls.front();
            const auto* r = declaredReset(ctrl);
            // A combinational reset can make simultaneous assertion
            // impossible even if each reset is individually feasible.
            if (cause) {
                if ((bit >> 1) == (cause->root->bit >> 1) || ctrl == BitGraph::False ||
                    case_nodes_.contains(ctrl >> 1) || !assertedBy(bit, *cause))
                    return false;
            } else if (ctrl == BitGraph::True) {
                // A writer held in reset can feed a running reader. Keep
                // this distinct from the payload's own released reset.
                if (contains(query_.payload, bit) || !query_.original_model ||
                    !BitGraph::isConstant(model_.ungated(bit)))
                    return false;
            } else if ((!isInput(ctrl) && !isRegister(ctrl)) || case_nodes_.contains(ctrl >> 1) || !r) {
                return false;
            }
            const auto base = ctrl == BitGraph::True ? constantOf(model_.ungated(bit), {}, {})
                                                     : constantOf(model_.ungated(bit), {{ctrl >> 1, !(ctrl & 1)}}, {});
            if (!base || !originalLoad(bit, cause ? nullptr : r, *base))
                return false;
            // An auxiliary domain can supply a mode only after its own
            // reset has established that value. Record both prerequisites.
            if (auto mode = requested.find(bit >> 1); mode != requested.end()) {
                if (mode->second != *base)
                    return false;
                case_nodes_.insert(*mode);
            }
            controls.emplace(bit, ctrl);
            known.emplace(bit, *base);
            return true;
        };
        auto expand = [&] {
            Word leaves;
            for (const auto& [node, value] : place_)
                if (isRegister(node << 1) && !tried.contains(node << 1))
                    leaves.push_back(node << 1);
            std::ranges::sort(leaves);
            bool added = false;
            for (Bit leaf : leaves) {
                if (controls.size() >= limit) {
                    clipped = true;
                    break;
                }
                added |= include(leaf);
            }
            return added;
        };
        if (!request) {
            for (Bit bit : query_.payload)
                if (!include(bit))
                    return {};
        }

        // Establish any requested auxiliary state before expanding a wide decoder.
        for (const auto& [node, value] : requested)
            if (!case_nodes_.contains(node))
                include(node << 1);
        Held running = case_nodes_;
        bool changed;
        bool usedStartup;
        // Startup traces can read additional registers. Only slice the
        // ordinary induction, whose reads are all captured by constantOf.
        const bool followReads = !startup && !request;
        std::unordered_set<Bit> visited;
        Word pending;
        do {
            usedStartup = false;
            changed = false;
            if (request) {
                // Recheck the port after each removal. Never assume
                // the request itself or the contents of the array.
                const auto level = constantOf(*request, running, known);
                if (!level && expand()) {
                    changed = true;
                    continue;
                }
                if (level != false || known.empty())
                    return {};
            }
            // Rebuild the dependency closure on each pass. A dropped
            // selector can expose an entirely different arm of a mux.
            visited.clear();
            pending.clear();
            auto visit = [&](Bit bit) {
                if (known.contains(bit) && visited.insert(bit).second)
                    pending.push_back(bit);
            };
            if (followReads) {
                for (Bit bit : query_.payload)
                    visit(bit);
            } else {
                for (const auto [bit, ctrl] : controls)
                    visit(bit);
            }
            Word remove;
            for (size_t i = 0; i < pending.size(); ++i) {
                const Bit bit = pending[i], ctrl = controls.at(bit);
                effort_.spend(1);
                if (case_nodes_.contains(bit >> 1) || ctrl == BitGraph::True)
                    continue;
                // Check just this register's update. Other clocks may stutter,
                // and the other resets need not release in a particular order.
                running.emplace(ctrl >> 1, bool(ctrl & 1));
                const auto next = constantOf(model_.ungated(bit), running, known);
                running.erase(ctrl >> 1);
                if (followReads) {
                    const auto first = pending.size();
                    for (const auto [node, level] : place_)
                        if (level != UnknownLevel)
                            visit(node << 1);
                    std::sort(pending.begin() + first, pending.end());
                }
                if (next == known.at(bit))
                    continue;
                if (!next && expand()) {
                    changed = true;
                    continue;
                }
                if (startup && !next) {
                    running.emplace(ctrl >> 1, bool(ctrl & 1));
                    const bool stable = startupHolds(bit, running, known, dropped);
                    running.erase(ctrl >> 1);
                    if (stable) {
                        usedStartup = true;
                        continue;
                    }
                }
                if (contains(query_.payload, bit))
                    return {};
                remove.push_back(bit);
            }
            for (Bit bit : remove) {
                if (startup)
                    dropped.emplace(bit, known.at(bit));
                controls.erase(bit);
                known.erase(bit);
                changed = true;
            }
        } while (changed);

        std::set<std::string> resets;
        std::set<std::string> asserted;
        for (const auto [bit, ctrl] : controls) {
            if (!visited.contains(bit))
                continue;
            if (!cause && ctrl == BitGraph::True) {
                asserted.insert(nameOf(bit));
                continue;
            }
            const auto& r = cause ? *cause->root : *declaredReset(ctrl);
            resets.insert(r.name + (r.active_high ? " high" : " low"));
        }
        if (resets.empty())
            return {};
        HoldCheck check;
        check.status = HoldCheck::Status::Proven;
        check.reset_masked = request.has_value();
        check.reset_invariant = !request;
        check.reason = (request ? "The request stays low" : nameOf(query_.payload) + " retains its reset value") +
                       " by induction over " + std::to_string(visited.size()) +
                       " register bits across independently advancing clocks.";
        if (usedStartup)
            check.reason += " Startup transitions of registers sharing a clock and reset reach a fixed point.";
        if (!request && query_.capture.empty())
            check.reason += " The receiver could not be modeled.";
        std::string condition = "SGDC asynchronous reset";
        condition += resets.size() > 1 ? "s asserted together: " : " asserted: ";
        for (const auto& name : resets)
            condition += (name == *resets.begin() ? "" : ", ") + name;
        if (cause) {
            check.reason += " One reset assertion establishes the derived asynchronous loads.";
            check.assumptions.push_back(
                condition + ". External mode pins hold during reset and the declared mode holds from release.");
        } else {
            if (!asserted.empty()) {
                condition += ". Asynchronous reset of ";
                for (const auto& name : asserted)
                    condition += (name == *asserted.begin() ? "" : ", ") + name;
                condition += " has already taken effect before the first release and stays asserted";
            }
            check.assumptions.push_back(condition + ". The declared mode holds from the first release onward.");
        }
        recordCases(check);
        return check;
    }

    std::optional<HoldCheck> inactiveRequest(Bit bit) {
        std::erase_if(case_nodes_, [&](const auto& item) { return !isInput(item.first << 1); });
        bool clipped = false;
        if (auto proof = jointResetInvariant({}, MaxInvariantBits, clipped, nullptr, true, bit))
            return proof;

        // A single system reset can drive several derived port resets.
        // Use the request fan-in only to find candidate assertions.
        // The original graph must establish every load independently.
        constantOf(bit, case_nodes_, {});
        std::set<Bit> controls;
        for (const auto& [node, value] : place_) {
            const Bit x = node << 1;
            if (!isRegister(x) || !canTrack(x))
                continue;
            const auto& pins = model_.clocking(x).controls;
            if (pins.size() == 1 && !BitGraph::isConstant(pins.front()))
                controls.insert(pins.front());
        }
        for (Bit control : controls)
            if (auto proof = derivedResetFor(control, bit))
                return proof;
        return {};
    }

    // Search the backward path for a register whose reset level
    // excludes an edge. Prove that level independently of the path.
    std::optional<HoldCheck> controllerGuard(const Word& state, unsigned successor, const Held& running,
                                             std::unordered_map<Bit, bool> prior, Bit reset, Bit& held) {
        std::set<Bit> reads;
        for (Bit x : state) {
            if (constantOf(model_.ungated(x), running, prior))
                continue;
            for (auto [node, level] : place_)
                if (level == UnknownLevel && isRegister(node << 1))
                    reads.insert(node << 1);
        }
        for (Bit x : reads) {
            if (contains(query_.capture, x) || model_.clocking(x).controls != model_.clocking(state.front()).controls)
                continue;
            const auto d = model_.ungated(x);
            const auto v = constantOf(d, {{reset >> 1, !(reset & 1)}}, {});
            if (!v)
                continue;
            prior.emplace(x, *v);
            bool blocked = false;
            for (size_t j = 0; j < state.size(); ++j)
                if (constantOf(model_.ungated(state[j]), running, prior) == !((successor >> j) & 1u)) {
                    blocked = true;
                    break;
                }
            prior.erase(x);
            if (!blocked)
                continue;
            Search stage(model_, query_, inputs_);
            stage.effort_.left = effort_.left;
            std::erase_if(stage.case_nodes_, [&](const auto& item) { return !isInput(item.first << 1); });
            bool clipped = false;
            // A speculative guard must leave room for rechecking the controller.
            constexpr size_t MaxGuardBits = 32;
            held = x ^ Bit(*v);
            auto proof = stage.jointResetInvariant({}, MaxGuardBits, clipped, nullptr, false, held);
            effort_.left = stage.effort_.left;
            if (proof)
                return proof;
        }
        return {};
    }

    // A control word can advance while the sender stays at reset.
    // Track only the controller's encodings. Other inputs are free
    // again on each edge, including state omitted from this projection.
    std::optional<HoldCheck> controllerInvariant() {
        if (query_.payload.empty() || query_.payload.size() > MaxTracked || query_.declared_resets.empty() ||
            !isRegister(query_.payload.front()))
            return {};
        const auto clk = model_.clocking(query_.payload.front());
        if (clk.problem || clk.controls.size() != 1)
            return {};
        const Bit reset = clk.controls.front();
        const auto* root = declaredReset(reset);
        if (!root || (!isInput(reset) && !isRegister(reset)) || case_nodes_.contains(reset >> 1))
            return {};
        auto base = [&](Bit x) -> std::optional<bool> {
            if (!isRegister(x))
                return {};
            const auto& c = model_.clocking(x);
            if (c.problem || c.controls != clk.controls)
                return {};
            const auto v = constantOf(model_.ungated(x), {{reset >> 1, !(reset & 1)}}, {});
            if (!v || !originalLoad(x, root, *v))
                return {};
            return v;
        };
        std::unordered_map<Bit, bool> initial;
        for (Bit x : query_.payload) {
            const auto v = base(x);
            if (!v)
                return {};
            initial.emplace(x, *v);
        }
        std::erase_if(case_nodes_, [&](const auto& item) {
            const Bit x = item.first << 1;
            return !isInput(x) && base(x) != item.second;
        });
        Held running = case_nodes_;
        running.emplace(reset >> 1, bool(reset & 1));
        const Word candidates = leavesOf(model_.ungated(query_.payload.front()));
        std::unordered_set<const slang::ast::ValueSymbol*> seen;
        for (Bit candidate : candidates) {
            if (!isRegister(candidate) || contains(query_.payload, candidate))
                continue;
            const auto* symbol = g_.leafOf(candidate).symbol;
            if (!symbol || !seen.insert(symbol).second)
                continue;
            const auto state = model_.value(*symbol);
            if (state.size() < 2 || state.size() > 4)
                continue;
            unsigned start = 0;
            bool valid = true;
            for (size_t i = 0; i < state.size(); ++i) {
                const Bit x = state[i];
                const auto v = base(x);
                if (!v || running.contains(x >> 1) || contains(query_.payload, x) || contains(query_.capture, x) ||
                    model_.clocking(x).block != model_.clocking(candidate).block) {
                    valid = false;
                    break;
                }
                start |= unsigned(*v) << i;
            }
            if (!valid)
                continue;
            const unsigned count = 1u << state.size();
            std::vector<unsigned> reached{start}, predecessor(count);
            std::optional<HoldCheck> guard;
            Bit held = BitGraph::False;
            auto seed = initial;
            auto valuation = [&](unsigned code) {
                auto known = seed;
                for (size_t j = 0; j < state.size(); ++j)
                    known.emplace(state[j], (code >> j) & 1u);
                return known;
            };
            for (size_t i = 0; i < reached.size();) {
                const unsigned current = reached[i++];
                const auto known = valuation(current);
                for (Bit x : query_.payload)
                    if (constantOf(model_.ungated(x), running, known) != known.at(x))
                        valid = false;
                if (!valid) {
                    if (guard || current == start)
                        break;
                    for (unsigned bad = current; !guard && bad != start; bad = predecessor[bad])
                        guard = controllerGuard(state, bad, running, valuation(predecessor[bad]), reset, held);
                    if (!guard)
                        break;
                    seed.emplace(held & ~Bit(1), bool(held & 1));
                    // Revisit every path, including other ways to reach this state.
                    reached.resize(1);
                    i = 0;
                    valid = true;
                    continue;
                }

                // Resolve shared digital controls together. Independent
                // don't-care bits could turn a 3 -> 4 step into a spurious
                // 7. Never correlate an opaque or asynchronous sample.
                auto advance = [&](auto&& self, unsigned depth) -> void {
                    unsigned fixed = 0, value = 0;
                    std::optional<Bit> split;
                    for (size_t j = 0; j < state.size(); ++j) {
                        if (auto v = constantOf(model_.ungated(state[j]), running, known)) {
                            fixed |= 1u << j;
                            value |= unsigned(*v) << j;
                            continue;
                        }
                        if (split || depth == 6)
                            continue;
                        for (auto [node, level] : place_) {
                            if (level != UnknownLevel)
                                continue;
                            const Bit x = node << 1;
                            if (isRegister(x)) {
                                const auto& c = model_.clocking(x);
                                if (c.problem || c.edge != model_.clocking(state[j]).edge || c.controls != clk.controls)
                                    continue;
                            } else if (!isInput(x)) {
                                continue;
                            }
                            if (!split || x < *split)
                                split = x;
                        }
                    }
                    if (split) {
                        running.emplace(*split >> 1, false);
                        self(self, depth + 1);
                        running.at(*split >> 1) = true;
                        self(self, depth + 1);
                        running.erase(*split >> 1);
                        return;
                    }
                    // The depth bound widens the successor set. Every
                    // encoding consistent with the known bits must pass.
                    for (unsigned code = 0; code < count; ++code)
                        if ((code & fixed) == value && !contains(reached, code)) {
                            predecessor[code] = current;
                            reached.push_back(code);
                        }
                };
                advance(advance, 0);
            }
            if (!valid)
                continue;
            HoldCheck check;
            check.status = HoldCheck::Status::Proven;
            check.reset_invariant = true;
            check.reason = nameOf(query_.payload) + " retains its reset value across " +
                           std::to_string(reached.size()) + " reachable encodings in the abstraction of " +
                           nameOf(state) + ".";
            check.assumptions.push_back("SGDC asynchronous reset " + root->name +
                                        " asserts before the interval. The declared mode holds from release. "
                                        "Controller bits sample a common digital input valuation at each edge.");
            if (guard) {
                check.reason += " " + bitName(held & ~Bit(1)) + " retains its reset value by separate induction.";
                check.assumptions.push_back(guard->assumptions.front());
                check.assumptions.push_back("All listed resets must be asserted together before the first release.");
            }
            recordCases(check);
            return check;
        }
        return {};
    }

    using Code = std::unordered_map<Bit, bool>;

    bool retains(Bit sender, const Held& released, Code state) {
        const Bit d = model_.ungated(sender);
        state.emplace(sender, false);
        if (constantOf(d, released, state) != false)
            return false;
        state.at(sender) = true;
        return constantOf(d, released, state) == true;
    }

    static void assignCode(Code& code, const Word& bits, unsigned n) {
        for (size_t j = 0; j < bits.size(); ++j)
            code[bits[j]] = (n >> j) & 1u;
    }

    // A coincident receiver may sample old or new independently per
    // bit. If that can look like completion, the actual successor
    // must agree, including bits already at their target levels.
    bool safeDecode(const Held& running, const Word& state, const Code& done, std::vector<Code>& entries) {
        if (state.empty() || state.size() > 6)
            return false;
        for (unsigned i = 0; i < (1u << state.size()); ++i) {
            Code prior;
            assignCode(prior, state, i);
            if (prior == done)
                continue;
            bool entry = false;
            auto check = [&](auto&& self, unsigned depth) -> bool {
                bool unsafe = false;
                unsigned changing = 0;
                std::optional<Bit> split;
                for (Bit x : state) {
                    const auto next = constantOf(model_.ungated(x), running, prior);
                    if (prior.at(x) != done.at(x)) {
                        if (next == !done.at(x))
                            return true;
                        changing += !next;
                    } else if (next != done.at(x)) {
                        unsafe = true;
                    }
                    if (next || depth == 4)
                        continue;
                    // Only split a register sampled on this same event.
                    // Foreign and opaque samples remain independent.
                    for (const auto [node, level] : place_) {
                        const Bit y = node << 1;
                        if (level == UnknownLevel && (!split || y < *split) && isRegister(y) && !prior.contains(y) &&
                            canTrack(y) && sameTicks(x, y))
                            split = y;
                    }
                }
                if (split && (unsafe || changing > 1)) {
                    prior.emplace(*split, false);
                    const bool low = self(self, depth + 1);
                    prior.at(*split) = true;
                    const bool high = low && self(self, depth + 1);
                    prior.erase(*split);
                    return high;
                }
                entry = true;
                return !unsafe;
            };
            if (!check(check, 0))
                return false;
            if (entry)
                entries.push_back(std::move(prior));
        }
        return !entries.empty();
    }

    // Check that the upstream controller has already frozen the sender
    // on every possible entry, including from illegal codes.
    std::optional<std::string> upstreamCompletion(Bit sender, const Held& running, const Word& state, const Code& done,
                                                  std::vector<Code>& entries) {
        constexpr size_t MaxCodeBits = 6;
        auto mayEnter = [&](const Code& prior) {
            for (Bit bit : state)
                if (constantOf(model_.ungated(bit), running, prior) == !done.at(bit))
                    return false;
            return true;
        };
        std::unordered_set<const slang::ast::ValueSymbol*> seen;
        const Word leaves = leavesOf(model_.ungated(sender));
        for (Bit candidate : leaves) {
            if (candidate == sender || !isRegister(candidate) || done.contains(candidate))
                continue;
            const auto* symbol = g_.leafOf(candidate).symbol;
            if (!symbol || !seen.insert(symbol).second)
                continue;
            const auto inner = model_.value(*symbol);
            if (inner.empty() || inner.size() > MaxCodeBits || std::ranges::any_of(inner, [&](Bit x) {
                    if (x == sender || done.contains(x) || !isRegister(x) || !canTrack(x))
                        return true;
                    return !sameTicks(sender, x);
                }))
                continue;
            bool valid = true;
            for (unsigned i = 0; valid && i < (1u << inner.size()); ++i) {
                Code values;
                assignCode(values, inner, i);
                if (retains(sender, running, values) && std::ranges::all_of(inner, [&](Bit x) {
                        return constantOf(model_.ungated(x), running, values) == values.at(x);
                    }))
                    continue;
                // This inner code is not known to hold forever. No outer
                // transition to done may be possible from it.
                for (auto& prior : entries) {
                    assignCode(prior, inner, i);
                    if (mayEnter(prior)) {
                        valid = false;
                        break;
                    }
                }
            }
            for (auto& prior : entries)
                for (Bit x : inner)
                    prior.erase(x);
            if (valid)
                return nameOf(inner);
        }
        return {};
    }

    // The asynchronous load may itself copy data. Select the normal
    // arm before looking for feedback, also inside a redundant reset test.
    std::vector<HoldCheck::CopyLane> captureCopies() {
        using Kind = BitGraph::Kind;
        std::vector<HoldCheck::CopyLane> lanes;
        effort_.spend(query_.payload.size());
        const std::unordered_set<Bit> sources(query_.payload.begin(), query_.payload.end());
        auto select = [&](Bit x) {
            const auto& leaf = g_.leafOf(x);
            return BitModel::selectOf(*leaf.symbol, leaf.bit);
        };
        std::map<Bit, std::optional<bool>> tests;
        Bit previous = BitGraph::False;
        for (Bit dest : query_.capture) {
            if (!isRegister(dest) || !g_.leafOf(dest).symbol)
                continue;
            const auto& c = model_.clocking(dest);
            if (c.problem || c.controls.size() > 1)
                continue;
            const Bit reset = c.controls.empty() ? BitGraph::False : c.controls.front();
            if (reset == BitGraph::True)
                continue;
            if (previous != reset) {
                previous = reset;
                tests.clear();
            }
            auto released = [&](Bit x) -> std::optional<bool> {
                if (reset == BitGraph::False)
                    return {};
                auto [it, added] = tests.try_emplace(x);
                if (added)
                    it->second = constantOf(x, {{reset >> 1, bool(reset & 1)}}, {});
                return it->second;
            };
            Bit d = model_.ungated(dest);
            bool guarded = false;
            while (!sources.contains(d)) {
                effort_.spend(1);
                const auto n = g_.node(d);
                const Bit flip = d & 1;
                if (n.kind == Kind::And && (n.a == (reset ^ 1) || n.b == (reset ^ 1))) {
                    d = (n.a == (reset ^ 1) ? n.b : n.a) ^ flip;
                } else if (n.kind == Kind::Mux) {
                    const Bit yes = n.b ^ flip, no = n.c ^ flip;
                    if (auto value = released(n.a)) {
                        d = *value ? yes : no;
                    } else if (yes == dest || no == dest) {
                        guarded = true;
                        d = yes == dest ? no : yes;
                    } else {
                        break;
                    }
                } else {
                    break;
                }
            }
            if (sources.contains(d) && isRegister(d) && g_.leafOf(d).symbol)
                lanes.push_back({select(d), select(dest), guarded});
        }
        return lanes;
    }

    size_t spent() const { return query_.effort - effort_.left; }

    // A sticky source flag sampled by two destination stages makes a
    // stronger claim than "the write was disabled on the capture edge".
    // If the second stage is high, the sender was already frozen at
    // the preceding destination edge, even for coincident clock ticks.
    std::optional<HoldCheck> completionInvariant() {
        const Bit sender = query_.payload.front();
        auto plain = [&](Bit x) {
            if (!isRegister(x) || !canTrack(x))
                return false;
            const auto& c = model_.clocking(x);
            return c.runs == BitGraph::True && !BitGraph::isConstant(c.edge);
        };
        if (!plain(sender) || model_.clocking(sender).controls.size() != 1 || !plain(query_.capture.front()))
            return {};
        const auto src = model_.clocking(sender);
        const auto dst = model_.clocking(query_.capture.front());
        const Bit sr = src.controls.front();
        auto root = [&](Bit r) -> const HoldQuery::DeclaredReset* {
            if ((!isInput(r) && !isRegister(r)) || case_nodes_.contains(r >> 1))
                return nullptr;
            return declaredReset(r);
        };
        const auto* source = root(sr);
        if (!source || src.edge == dst.edge || dst.gate != BitGraph::True || !dst.latches.empty())
            return {};
        const auto transfer = connected();
        if (transfer.payload.empty() || transfer.capture.size() != query_.capture.size() ||
            std::ranges::any_of(transfer.capture, [&](Bit x) {
                return !plain(x) || controlMayRead(x) || !sameTicks(x, query_.capture.front(), false);
            }))
            return {};
        auto starts = [&](Bit x, Bit reset, const auto* r) {
            return constantOf(model_.ungated(x), {{reset >> 1, !(reset & 1)}}, {}) == false &&
                   originalLoad(x, r, false);
        };
        auto local = [&](Bit x) {
            return x != sender && !contains(query_.capture, x) && plain(x) && model_.clocking(x).controls.size() == 1 &&
                   sameTicks(x, query_.capture.front(), false);
        };
        std::set<Bit> candidates;
        for (const auto& group : inputs_.groups)
            for (Bit x : group.leaves) {
                effort_.spend(1);
                if (isRegister(x) && !candidates.contains(x) && local(x))
                    candidates.insert(x);
            }
        for (Bit second : candidates) {
            const Bit dr = model_.clocking(second).controls.front();
            const auto* receiver = root(dr);
            if (!receiver || !starts(second, dr, receiver))
                continue;
            const Held released{{dr >> 1, bool(dr & 1)}};
            auto copy = [&](Bit x, Bit input) {
                const Bit d = model_.ungated(x);
                return constantOf(d, released, {{input, false}}) == false &&
                       constantOf(d, released, {{input, true}}) == true;
            };
            const Word drivers = leavesOf(model_.ungated(second));
            for (Bit first : drivers) {
                if (first == second || !local(first) || model_.clocking(first).controls.front() != dr ||
                    !starts(first, dr, receiver) || !copy(second, first))
                    continue;
                std::unordered_map<Bit, bool> disabled{{second, false}};
                Bdd bdd(effort_, std::min(query_.bdd_nodes, MaxMaskNodes));
                if (!blocked(transfer, bdd, false, &disabled))
                    continue;
                // A decoded status bit can be a conjunction of either
                // polarity. Prove every literal necessary, then require the
                // entire code to be absorbing, including unused encodings.
                const Bit request = model_.ungated(first);
                Code done;
                Word state;
                bool inactive = false;
                const Word leaves = leavesOf(request);
                for (Bit x : leaves) {
                    if (x == sender || !plain(x) || !sameTicks(x, sender))
                        continue;
                    const bool high = constantOf(request, released, {{x, false}}) == false;
                    if (!high && constantOf(request, released, {{x, true}}) != false)
                        continue;
                    const auto init = constantOf(model_.ungated(x), {{sr >> 1, !(sr & 1)}}, {});
                    if (!init || !originalLoad(x, source, *init))
                        continue;
                    inactive |= high != *init;
                    state.push_back(x);
                    done.emplace(x, high);
                }
                const Held running{{sr >> 1, bool(sr & 1)}};
                if (!inactive || constantOf(request, released, done) != true || std::ranges::any_of(state, [&](Bit x) {
                        return constantOf(model_.ungated(x), running, done) != done.at(x);
                    }))
                    continue;
                std::vector<Code> entries;
                if (!safeDecode(running, state, done, entries))
                    continue;
                std::string driver = bitName(state.front());
                if (!retains(sender, running, done)) {
                    auto prior = upstreamCompletion(sender, running, state, done, entries);
                    if (!prior)
                        continue;
                    driver = *prior + " before completion of " + driver;
                }
                HoldCheck check;
                check.status = HoldCheck::Status::Proven;
                check.completion_invariant = true;
                check.reason = bitName(sender) + " holds in the terminal state of " + driver + ". " + bitName(first) +
                               " and " + bitName(second) + " delay its use until completion.";
                check.assumptions.push_back("SGDC asynchronous resets " + source->name + " and " + receiver->name +
                                            " assert together before either releases and remain "
                                            "inactive thereafter. Both stages start low.");
                return check;
            }
        }
        return {};
    }

    // A second, independently observed pipeline can witness elapsed
    // edges. Its request alone, or just its first stage, cannot.
    std::optional<HoldCheck> settledInvariant() {
        if (query_.payload.size() != 1 || !isRegister(query_.payload.front()) || case_nodes_.empty())
            return {};
        const Bit sender = query_.payload.front();
        const auto clock = model_.clocking(sender);
        if (clock.problem || clock.controls.size() != 1)
            return {};
        const Bit reset = clock.controls.front();
        auto root = [&](Bit r) -> const HoldQuery::DeclaredReset* {
            if ((!isInput(r) && !isRegister(r)) || case_nodes_.contains(r >> 1))
                return nullptr;
            return declaredReset(r);
        };
        const auto* stages = root(reset);
        if (!stages || constantOf(clock.edge, {{reset >> 1, bool(reset & 1)}}, {}).has_value())
            return {};

        // A mode transition can create an edge on only one of two
        // otherwise identical clocks. Compare the original clock pins.
        std::optional<Bit> common;
        auto sameEdge = [&](Bit bit) {
            if (!query_.original_model)
                return true;
            auto& raw = query_.original_model();
            const auto& leaf = g_.leafOf(bit);
            const auto word = raw.value(*leaf.symbol);
            if (leaf.bit >= word.size() || raw.graph.node(word[leaf.bit]).kind != BitGraph::Kind::Register)
                return false;
            const auto& original = raw.clocking(word[leaf.bit]);
            if (original.problem || original.gate != BitGraph::True || original.runs != BitGraph::True ||
                !original.latches.empty() || BitGraph::isConstant(original.edge))
                return false;
            if (!common)
                common = original.edge;
            return original.edge == *common;
        };
        auto starts = [&](Bit bit, Bit ctrl, const HoldQuery::DeclaredReset* r, bool value) {
            return constantOf(model_.ungated(bit), {{ctrl >> 1, !(ctrl & 1)}}, {}) == value &&
                   originalLoad(bit, r, value);
        };
        auto stage = [&](Bit bit) {
            const auto& c = model_.clocking(bit);
            return !c.problem && c.edge == clock.edge && c.controls == clock.controls && c.gate == BitGraph::True &&
                   c.runs == BitGraph::True && c.latches.empty() && starts(bit, reset, stages, false) && sameEdge(bit);
        };
        auto previous = [&](Bit bit) -> std::optional<Bit> {
            const Bit d = model_.ungated(bit);
            const Held released{{reset >> 1, bool(reset & 1)}};
            for (Bit x : leavesOf(d)) {
                if (x == bit || x >> 1 == reset >> 1 || !isRegister(x))
                    continue;
                if (constantOf(d, released, {{x, false}}) == false && constantOf(d, released, {{x, true}}) == true)
                    return x;
            }
            return {};
        };
        const auto first = previous(sender);
        if (!first || !stage(sender) || !stage(*first))
            return {};
        const auto cfg = previous(*first);
        if (!cfg || *cfg == sender || contains(query_.capture, *cfg))
            return {};
        const auto& source = model_.clocking(*cfg);
        if (source.problem || source.controls.size() != 1)
            return {};
        const Bit ctrl = source.controls.front();
        const auto* config = root(ctrl);
        if (!config || !starts(*cfg, ctrl, config, true) ||
            constantOf(model_.ungated(*cfg), {{ctrl >> 1, bool(ctrl & 1)}}, {{*cfg, true}}) != true)
            return {};

        for (const auto& [node, high] : case_nodes_) {
            const Bit marker = node << 1;
            if (!high || !isRegister(marker) || marker == *first || marker == *cfg || !stage(marker))
                continue;
            const auto start = previous(marker);
            if (!start || *start == sender || *start == *first || *start == *cfg || !stage(*start))
                continue;
            if (constantOf(model_.ungated(*start), {{reset >> 1, bool(reset & 1)}},
                           {{*start, false}, {marker, false}}) == false)
                continue;
            const auto& observed = query_.case_assumptions[case_node_index_.at(node)];
            HoldCheck check;
            check.status = HoldCheck::Status::Proven;
            check.settled_invariant = true;
            check.reason = bitName(sender) +
                           " holds one after two completed edges of the common clock. "
                           "Both synchronizer stages sample a configuration bit that stays high from reset.";
            check.assumptions.push_back("SGDC asynchronous resets " + stages->name + " and " + config->name +
                                        " overlap before release and stay inactive afterwards. "
                                        "The configuration mode holds from release.");
            check.assumptions.push_back("Observe only when " + observed.name + " is " + (observed.high ? "1" : "0") +
                                        " after release.");
            return check;
        }
        return {};
    }

    std::optional<HoldCheck> selectedInvariant() {
        if (query_.payload.size() < 2 || query_.capture.empty() ||
            !std::ranges::all_of(query_.payload, [&](Bit x) { return isRegister(x); }))
            return {};
        const auto transfer = connected();
        if (transfer.payload.empty() || transfer.payload.size() == query_.payload.size() ||
            transfer.payload.size() > MaxInvariantBits || transfer.capture.size() != query_.capture.size() ||
            std::ranges::any_of(transfer.capture, [&](Bit x) { return controlMayRead(x); }))
            return {};

        // A sibling lane cannot become an independent assumption just
        // because this receiver does not directly sample it.
        auto subset = query_;
        subset.payload = transfer.payload;
        auto endpoint = [&](const auto& item) { return contains(query_.payload, item.bit & ~Bit(1)); };
        std::erase_if(subset.case_assumptions, endpoint);
        std::erase_if(subset.declared_resets, endpoint);
        Search sender(model_, subset, inputs_);
        auto check = sender.sourceInvariant();
        if (!check) {
            bool clipped = false;
            const auto requested = sender.case_nodes_;
            check = sender.resetInvariant(requested, clipped, MaxInvariantBits);
            if (!check && !subset.declared_resets.empty()) {
                std::erase_if(sender.case_nodes_, [&](const auto& item) { return !isInput(item.first << 1); });
                check = sender.jointResetInvariant({}, MaxInvariantBits, clipped, nullptr, true);
            }
        }
        if (!check)
            return {};
        // Whole-word consumers must never treat a partial proof as
        // retention of every lane, even if they ignore the bit list.
        check->source_invariant = check->reset_invariant = false;
        for (Bit bit : transfer.payload)
            check->invariant_bits.push_back(bitName(bit));
        check->reason = "Only the listed sender bits reach this receiver. " + check->reason;
        return check;
    }

    std::optional<HoldCheck> modeMasked() {
        // Use only independent mode variables. A selected wire can be
        // the sender or receiver itself, even through an inversion.
        std::unordered_map<Bit, bool> fixed;
        for (const auto& [node, level] : case_nodes_)
            if (isRegister(node << 1) || isInput(node << 1))
                fixed.emplace(node << 1, level);
        if (fixed.empty())
            return {};
        const auto transfer = connected();
        if (transfer.payload.empty() || transfer.capture.empty() ||
            std::ranges::any_of(transfer.capture, [&](Bit x) { return controlMayRead(x); }))
            return {};
        Bdd bdd(effort_, std::min(query_.bdd_nodes, MaxMaskNodes));
        if (!blocked(transfer, bdd, false, &fixed)) {
            // A completed pipeline can close the receiver's data path
            // without a case assignment on the pipeline output itself.
            if (query_.declared_resets.empty())
                return {};
            auto guard = query_;
            guard.capture.insert(guard.capture.end(), query_.payload.begin(), query_.payload.end());
            std::unordered_set<Bit> tried;
            for (const auto& group : inputs_.groups) {
                for (Bit x : group.leaves) {
                    if (!isRegister(x) || fixed.contains(x) || contains(guard.capture, x) || !tried.insert(x).second)
                        continue;
                    // Only inspect a guard's upstream clock and reset
                    // logic if a high level would actually close the path.
                    fixed.emplace(x, true);
                    const bool closed = blocked(transfer, bdd, false, &fixed);
                    fixed.erase(x);
                    if (!closed)
                        continue;
                    guard.payload = {x};
                    guard.effort = effort_.left;
                    Search stage(model_, guard, inputs_);
                    auto settled = stage.settledInvariant();
                    effort_.left = stage.effort_.left;
                    if (!settled)
                        continue;
                    settled->settled_invariant = false;
                    settled->mode_masked = true;
                    settled->reason += " This level blocks the sender at the receiver.";
                    recordCases(*settled);
                    return settled;
                }
            }
            return {};
        }
        HoldCheck check;
        check.status = HoldCheck::Status::Proven;
        check.mode_masked = true;
        check.reason = "Independent mode levels block every data path from " + nameOf(query_.payload) + " to " +
                       nameOf(query_.capture) + ". Other data may still be captured.";
        recordCases(check);
        return check;
    }

    std::optional<HoldCheck> receiverInvariant() {
        // The transmitter can change independently at each use. A single
        // reset domain suffices for clear-only and sticky CSR inputs.
        if (query_.capture.empty() || query_.payload.empty())
            return {};
        if (auto fixed = heldReset()) {
            fixed->reset_held = false;
            fixed->receiver_invariant = true;
            fixed->reason = "Receiver " + fixed->reason;
            return fixed;
        }
        // A disabled write enable can leave arbitrary earlier data intact.
        // Prove feedback for both starting values before assuming reset.
        if (auto retained = sourceInvariant()) {
            retained->source_invariant = false;
            retained->receiver_invariant = true;
            return retained;
        }
        std::erase_if(case_nodes_, [&](const auto& item) { return !isInput(item.first << 1); });
        bool clipped = false;
        const auto requested = case_nodes_;
        auto proof = resetInvariant(requested, clipped, 0);
        if (proof) {
            proof->reset_invariant = false;
            proof->receiver_invariant = true;
            proof->reason =
                "Receiver " + nameOf(query_.payload) + " retains its reset value even with arbitrary source changes.";
        }
        return proof;
    }

    std::optional<HoldCheck> resetProofs() {
        // Finish a clipped sender proof before spending its remaining
        // budget tracing a potentially much wider receiver.
        const auto requested = case_nodes_;
        bool clipped = false;
        if (auto retained = resetInvariant(requested, clipped))
            return retained;
        if (clipped) {
            auto filtered = std::move(case_nodes_);
            case_nodes_ = requested;
            if (auto proof = resetInvariant(requested, clipped, MaxInvariantBits))
                return proof;
            case_nodes_ = std::move(filtered);
        }
        return resetMasked();
    }

    std::optional<HoldCheck> resetInvariant(const Held& requested, bool& clipped, size_t limit = MaxTracked) {
        if (query_.payload.empty() || query_.declared_resets.empty())
            return {};
        const Bit first = query_.payload.front();
        if (!isRegister(first))
            return {};
        const auto& controls = model_.clocking(first).controls;
        if (controls.size() != 1 || BitGraph::isConstant(controls[0]))
            return {};
        const Bit reset = controls[0];
        const auto* declaration = declaredReset(reset);
        if (!declaration)
            return {};

        // Only the exact asynchronous control can establish the base case.
        // Leave clocks, hardware updates, and all unrelated state free.
        const Held asserted{{reset >> 1, !(reset & 1)}};
        Held running{{reset >> 1, bool(reset & 1)}};
        bool useCases = false;
        auto initial = [&](Bit bit) -> std::optional<bool> {
            const auto& clock = model_.clocking(bit);
            if (clock.problem || clock.controls.size() != 1 || clock.controls[0] != reset)
                return {};
            const auto base = constantOf(model_.ungated(bit), asserted, {});
            if (!base || !originalLoad(bit, declaration, *base))
                return {};
            return base;
        };
        // A later idle state is useful for arbitrary-state retention, but
        // cannot serve as a premise from release if reset selects another state.
        std::erase_if(case_nodes_, [&](const auto& item) {
            const Bit bit = item.first << 1;
            return isRegister(bit) && initial(bit) != item.second;
        });
        std::unordered_map<Bit, bool> known;
        std::vector<std::string> guards;
        for (const Bit bit : query_.payload) {
            if (!isRegister(bit))
                return {};
            const auto start = initial(bit);
            if (!start)
                return {};
            const Bit d = model_.ungated(bit);
            known.emplace(bit, *start);
            auto value = constantOf(d, running, known);
            // Apply mode bits before expanding unrelated register cones.
            // The reset base above remains independent of these conditions.
            if (!value && !useCases && !case_nodes_.empty() && !case_nodes_.contains(reset >> 1)) {
                running.insert(case_nodes_.begin(), case_nodes_.end());
                useCases = true;
                value = constantOf(d, running, known);
            }
            if (value == start)
                continue;
            if (value)
                return {};

            // A masked interrupt can depend on a live event. Prove a
            // control stays at its reset value before using it in the data cone.
            Word candidates;
            for (const auto& [node, unused] : place_) {
                const Bit leaf = node << 1;
                if (isRegister(leaf) && !known.contains(leaf) && !contains(query_.capture, leaf))
                    candidates.push_back(leaf);
            }
            std::ranges::sort(candidates);
            for (const Bit leaf : candidates) {
                const auto v = initial(leaf);
                if (!v || constantOf(model_.ungated(leaf), running, {{leaf, *v}}) != v)
                    continue;
                known.emplace(leaf, *v);
                addName(guards, nameOf(leaf));
            }
            if (constantOf(d, running, known) != start)
                return limit ? jointResetInvariant(requested, limit, clipped) : std::nullopt;
        }
        HoldCheck check;
        check.status = HoldCheck::Status::Proven;
        check.reset_invariant = true;
        if (useCases)
            recordCases(check);
        check.reason = nameOf(query_.payload) + " retains its reset value at every source edge after release.";
        if (!guards.empty())
            check.reason += " Reset-stable controls include " + list(guards, 4) + ".";
        if (query_.capture.empty())
            check.reason += " The receiver could not be modeled.";
        check.assumptions.push_back("SGDC asynchronous reset " + declaration->name + " asserts " +
                                    (declaration->active_high ? "high" : "low") +
                                    " before the interval and stays inactive throughout it.");
        return check;
    }

    std::optional<HoldCheck> resetMasked() {
        if (query_.payload.empty() || query_.capture.empty() || query_.declared_resets.empty())
            return {};
        const auto transfer = connected();
        if (transfer.payload.empty() || transfer.capture.empty() ||
            std::ranges::any_of(transfer.capture, [&](Bit x) { return controlMayRead(x); }))
            return {};

        // An interrupt state can keep changing while its enable stays
        // low. Try one reset domain at a time, without constraining data,
        // bypasses, or unrelated state in the receiving logic.
        std::map<Bit, std::unordered_map<Bit, bool>> fixed;
        std::unordered_set<Bit> seen;
        const std::unordered_set<Bit> payload(query_.payload.begin(), query_.payload.end());
        for (const auto& group : inputs_.groups) {
            // Skip reset proofs for unrelated data lanes. Opaque logic
            // may read the payload. The final check still covers every lane.
            uint64_t readers = 0;
            for (size_t i = 0; i < group.leaves.size(); ++i)
                if (payload.contains(group.leaves[i]) || isOpaque(group.leaves[i]))
                    readers |= group.readers[i];
            for (size_t i = 0; i < group.leaves.size(); ++i) {
                const Bit bit = group.leaves[i];
                if (!(readers & group.readers[i]) || !isRegister(bit) || !seen.insert(bit).second ||
                    payload.contains(bit) || contains(query_.capture, bit) || case_nodes_.contains(bit >> 1))
                    continue;
                const auto& clock = model_.clocking(bit);
                if (clock.problem || clock.controls.size() != 1)
                    continue;
                const Bit ctrl = clock.controls.front();
                const auto* r = declaredReset(ctrl);
                if (!r || case_nodes_.contains(ctrl >> 1))
                    continue;
                const Bit d = model_.ungated(bit);
                const auto base = constantOf(d, {{ctrl >> 1, !(ctrl & 1)}}, {});
                if (base && constantOf(d, {{ctrl >> 1, bool(ctrl & 1)}}, {{bit, *base}}) == base &&
                    originalLoad(bit, r, *base))
                    fixed[ctrl].emplace(bit, *base);
            }
        }
        for (const auto& [ctrl, bits] : fixed) {
            Bdd bdd(effort_, std::min(query_.bdd_nodes, MaxMaskNodes));
            if (!blocked(transfer, bdd, false, &bits))
                continue;
            const auto& r = *declaredReset(ctrl);
            HoldCheck check;
            check.status = HoldCheck::Status::Proven;
            check.reset_masked = true;
            check.reason = "Reset-stable controls block every data path from " + nameOf(query_.payload) + " to " +
                           nameOf(query_.capture) + ". The source may still change.";
            check.assumptions.push_back("SGDC asynchronous reset " + r.name + " asserts " +
                                        (r.active_high ? "high" : "low") +
                                        " before the interval. The mode holds from release onward.");
            return check;
        }
        return {};
    }

    // Rebuild the register, clock and reset assumptions on a retry. All
    // attempts draw on the same work budget.
    static HoldResult check(BitModel& model, const HoldQuery& query, HoldInputs& inputs) {
        size_t remaining = query.effort;
        HoldResult result;
        std::optional<OpenGate> gate;
        for (bool delays : {true, false}) {
            Search search(model, query, inputs);
            search.allow_delay_ = delays;
            search.effort_.left = remaining;
            result = search.run();
            if ((result.direct_copy && result.no_condition) || result.check.status != HoldCheck::Status::Unproven)
                return result;
            if (query.schedule)
                return result;
            remaining = search.effort_.left;
            if (search.start_dependent_ && !search.held_in_reset_.empty() && remaining) {
                // Keep the initial diagnostic unless a longer reset proves the hold.
                Search retry(model, query, inputs);
                // Reserve a bounded share for a concrete startup trace if the
                // optional longer-reset proof exhausts the crossing budget.
                const auto reserved = search.canReplayStartup() ? std::min(MaxStartupSteps, remaining / 8) : 0;
                retry.effort_.left = remaining - reserved;
                retry.allow_delay_ = delays;
                retry.follow_reset_ = true;
                auto proof = retry.run();
                if (proof.check.status == HoldCheck::Status::Proven && !retry.reset_edges_.empty()) {
                    // Short reports can omit the assumptions list.
                    for (const auto& [edge, ticks] : retry.reset_edges_)
                        proof.check.reason +=
                            " This proof requires reset to cover " + retry.duration(edge, ticks) + ".";
                    return proof;
                }
                remaining = retry.effort_.left + reserved;
            }
            if (!delays || !search.tried_delay_) {
                if (remaining)
                    gate = search.openGate();
                if (!gate && remaining && (search.start_dependent_ || search.early_reset_ || search.fanout_) &&
                    search.canReplayStartup()) {
                    search.effort_.left = remaining;
                    search.reviewWitnesses(result.check);
                }
                break;
            }
        }
        // Holding an enable high restricts the possible input sequences.
        // It can exhibit a violation, but cannot establish a universal fact.
        if (gate) {
            Search witness(model, query, inputs);
            witness.effort_.left = remaining;
            witness.open_gate_ = gate;
            auto replay = witness.run();
            if (replay.check.status == HoldCheck::Status::Violated) {
                result.check = std::move(replay.check);
                result.edge_order = std::move(replay.edge_order);
            }
        }
        if (result.check.status == HoldCheck::Status::Unproven && query.classify_direct && !result.no_condition &&
            !result.direct_copy) {
            // Keep compact exclusions. Retry only when this reader actually
            // lost guard depth, never on the size of a previous cached cone.
            for (const auto steps : {std::min(MaxGuardSteps, query.effort * 3), 2 * MaxGuardSteps}) {
                Search probe(model, query, inputs);
                probe.effort_.left = steps;
                bool truncated = false;
                try {
                    if (probe.wideMasked(truncated)) {
                        result = {};
                        result.masked = result.no_condition = true;
                        result.check.status = HoldCheck::Status::Proven;
                        result.check.reason = "No bit of " + probe.nameOf(query.payload) + " reaches " +
                                              probe.nameOf(query.capture) + " through an enabled path at this edge.";
                        break;
                    }
                } catch (const GiveUp&) {
                    // Preserve the temporal diagnostic if the guard check is inconclusive.
                }
                if (!truncated)
                    break;
            }
        }
        return result;
    }

private:
    HoldResult run() {
        HoldResult out;
        bool controlCut = false;
        try {
            const Transfer transfer = connected(&controlCut);
            if (query_.classify_direct && directCopy(transfer)) {
                out.direct_copy = true;
                // A clock gate is a load enable, even on a plain D input.
                if (!query_.diagnose_direct && std::ranges::all_of(transfer.capture, [&](Bit bit) {
                        const auto& clock = model_.clocking(bit);
                        return isInput(clock.edge) && clock.latches.empty() && clock.gate == BitGraph::True &&
                               clock.runs == BitGraph::True;
                    })) {
                    out.no_condition = true;
                    return out;
                }
            }
            if (query_.diagnose_direct && !out.direct_copy)
                throw GiveUp{"Could not verify a direct copy of this payload."};
            if (isUnread(transfer)) {
                out.no_condition = true;
                out.masked = !transfer.payload.empty();
                out.check.status = HoldCheck::Status::Proven;
                out.check.reason = "No bit of " + nameOf(query_.payload) + " reaches " + nameOf(query_.capture) +
                                   (out.masked ? " through an enabled path at this edge." : ".");
                return out;
            }
            transfers_.push_back(transfer);
            const auto outcome = decide(transfer);
            // This rebuilds the whole word, losing the individual failing lane.
            const bool everyEdge = outcome == Outcome::Changes && doubt_.empty() && changesAtEveryEdge();
            nested_ = true;
            // A different transfer cannot borrow a previous delay proof.
            if (tracked_.size() > MaxTracked)
                trackOnly({});
            const auto clock = clockName(to_);
            if (outcome == Outcome::Changes) {
                if (!doubt_.empty())
                    throw GiveUp{doubt_};
                out.check.status = HoldCheck::Status::Violated;
                out.check.capture_window = window_;
                const bool first = window_ && !window_->previous_clock_step;
                if (!late_dependency_.empty())
                    out.check.reason = "The next value of " + late_dependency_ + ", which can change " +
                                       (first ? "before the first " + clock + " edge in this trace."
                                              : "after the previous " + clock + " edge.");
                else if (first)
                    out.check.reason = nameOf(transfer.payload) + " can change before the first " + clock +
                                       " edge in this trace, when " + nameOf(transfer.capture) + " captures it.";
                else
                    out.check.reason = nameOf(transfer.payload) + " can change after the last " + clock +
                                       " edge before " + nameOf(transfer.capture) + " captures it.";
                out.check.trace = trace_;
                if (query_.collect_order)
                    out.edge_order = edge_order_;
                if (divider_)
                    out.check.divider_replay = divider_->evidence;
                out.check.waveform = std::move(waveform_);
                out.every_edge = everyEdge;
            } else {
                if (outcome == Outcome::StartDependent) {
                    start_dependent_ = true;
                    throw GiveUp{"The result depends on the start value of " + list(start_names_, 4) +
                                 (held_in_reset_.empty() ? ", which no reset or initial value defines."
                                                         : ", which the reset does not define.")};
                }
                if (outcome == Outcome::Unused) {
                    // An idle source cannot exercise a transfer. Require a
                    // separate induction over the entire word from reset.
                    if (query_.diagnose_direct && !query_.schedule && !unreachable_capture_ &&
                        !query_.declared_resets.empty()) {
                        Search sender(model_, query_, inputs_);
                        sender.effort_.left = effort_.left;
                        try {
                            auto retained = sender.sourceInvariant();
                            if (!retained)
                                retained = sender.resetProofs();
                            if (retained && (retained->source_invariant || retained->reset_invariant)) {
                                out.check = std::move(*retained);
                                return out;
                            }
                        } catch (const GiveUp&) {
                            // Keep the non-exercised diagnostic.
                        }
                        effort_.left = sender.effort_.left;
                    }
                    out.no_condition = no_condition_;
                    out.check.reason = unused_ + inactivePins("search");
                    if (unreachable_capture_ && independentAtSettledD()) {
                        out.check.settled_data_independent = true;
                        out.check.arrival_probe = inspectArrivals();
                        out.check.reason += " In this binary model, changing only " + nameOf(query_.payload) +
                                            " cannot change the settled D input of " + nameOf(query_.capture) +
                                            ". Unequal path delays can still cause a glitch.";
                    }
                    return out;
                }
                phase_ = "review";
                if (!allHeld(1, &out.check)) {
                    out.no_condition = no_condition_;
                    return out;
                }
                if (!others_read_.empty()) {
                    if (!captureHeld(others_read_, transfer.capture))
                        std::ranges::for_each(others_read_, [&](Bit x) { addUnsettled(x); });
                    else if (query_.schedule) {
                        std::vector<std::string> names;
                        for (Bit x : others_read_)
                            addName(names, nameOf(x));
                        out.caveat += " The capture directly reads " + list(names, 4) +
                                      " across clocks. Data-hold does not establish control synchronization.";
                    }
                }
                if (!early_.empty()) {
                    std::set<Bit> words;
                    for (const Bit reader : early_)
                        for (const Bit input : inputsOf(reader))
                            for (const Bit source : sourcesOf(input).registers)
                                if (isForeign(source, reader))
                                    words.insert(source);
                    const bool held = captureHeld(words, {early_.begin(), early_.end()});
                    for (const Bit reader : early_)
                        if (!held || stagesOf(reader, true) < query_.sync_stages)
                            addUnsettled(reader);
                }
                if (initial_values_)
                    out.caveat += " The proof relies on declared initial values, not on a reset.";
                out.caveat += inactivePins("proof");
                if (!local_inputs_.empty() && (!guarded_copies_ || !others_read_.empty()))
                    out.caveat += " The input clock declaration does not establish a guarded payload copy. "
                                  "Check the capture logic for unsynchronized controls.";
                std::vector<std::string> names;
                for (const auto& [name, bits] : unsettled_) {
                    names.push_back(bits.empty() ? name : nameOf(bits));
                    for (Bit bit : bits)
                        if (isInput(bit) && g_.leafOf(bit).symbol)
                            addName(out.check.unsettled_inputs, g_.leafOf(bit).symbol->getHierarchicalPath());
                }
                if (!names.empty())
                    out.caveat +=
                        " The capture also depends on " + list(names, 4) + ", which no synchronizer has settled.";
                out.check.status = HoldCheck::Status::Proven;
                out.check.capture_interval = true;
                out.check.reason = nameOf(transfer.payload) + " cannot change between the last " + clock +
                                   " edge before a capture and the capture.";
            }
            out.check.assumptions = assumptions();
            if (opposite_replay_ && out.check.status == HoldCheck::Status::Violated)
                out.check.assumptions.emplace_back("Opposite edges of the destination clock alternate. The source and "
                                                   "selector load before the first receiving edge.");
            if (const auto& replay = out.check.divider_replay)
                out.check.assumptions.push_back("The independent parent clock " + replay->parent_clock +
                                                " can pause between steps. Divider state starts in reset and settles "
                                                "after each parent edge.");
            if (out.check.status == HoldCheck::Status::Proven)
                out.check.assumptions.insert(out.check.assumptions.end(), local_inputs_.begin(), local_inputs_.end());
        } catch (const GiveUp& e) {
            out.check = {.reason = e.reason};
            out.check.clock_replay = std::move(clock_replay_);
            if (controlCut) {
                out.check.async_control_cut = true;
                out.check.reason += " With other FF outputs fixed, every data route passes through that control "
                                    "and the clock is independent. Check asynchronous changes and reset timing.";
            }
            if (e.resource)
                out.check.resource_limit = std::make_shared<HoldCheck::ResourceLimit>(
                    e.resource, phase_, e.limit, query_.effort, spent(), tracked_.size(), peak_rings_);
            if (e.requested)
                out.check.step_limit = std::make_shared<HoldCheck::StepLimit>(
                    phase_, query_.effort, spent(), e.requested, tracked_.size(), peak_rings_, query_.max_steps);
        }
        out.no_condition = no_condition_;
        return out;
    }

    enum class Outcome { Held, Unused, Changes, StartDependent };

    // A word of one clock and the registers of another clock that read it.
    struct Transfer {
        Word payload, capture;
    };

    enum class Kind : uint8_t { State, Fresh, Dirty, Phase, Choice, Input, Register, Unknown, Probe };
    struct Variable {
        Kind kind;
        Bit leaf = 0;       // the register, input or Opaque leaf it stands for
        Bit by = 0;         // the register or latch that reads it (Fresh: the clock), or 0 when it is shared
        bool after = false; // its value after the clock edge, as an asynchronous control sees it
        auto operator<=>(const Variable&) const = default;
    };
    static bool isState(const Variable& v) {
        return v.kind == Kind::State || v.kind == Kind::Fresh || v.kind == Kind::Dirty || v.kind == Kind::Phase;
    }
    // Chosen by the environment. The other variables hide a part of the design.
    static bool isFree(const Variable& v) { return v.kind == Kind::Choice || v.kind == Kind::Input; }
    // Hidden values that can follow the inputs of the same step.
    static bool isLate(const Variable& v) {
        return v.kind == Kind::Unknown || v.kind == Kind::Probe || (v.kind == Kind::Register && v.after);
    }

    // In place of a clock, for a step in which only inputs change.
    static constexpr Bit NoClock = 1;

    // How one register reads the design.
    struct View {
        Bit reader, clock;
        Bit step = 0;                // the clock that has just ticked, for asynchronous controls
        Fn self = None;              // then the reader's own value at that moment
        const Word* probe = nullptr; // payload bits whose influence is measured
        bool apart = false;          // `memo` starts with the values of some nodes
        bool before = false;         // asynchronous controls, right before an edge
        std::unordered_map<uint32_t, Fn> memo;
        std::unordered_map<Bit, uint32_t> input_levels;
    };

    // ── Names ──

    std::string nameOf(Bit leaf) const {
        const auto& l = g_.leafOf(leaf);
        if (!l.symbol)
            return l.what ? l.what : "a signal";
        const auto path = l.symbol->getHierarchicalPath();
        const auto dot = path.find('.');
        return dot == std::string::npos ? path : path.substr(dot + 1);
    }
    std::string bitName(Bit leaf) const {
        const auto& l = g_.leafOf(leaf);
        return nameOf(leaf) + (l.symbol ? BitModel::selectOf(*l.symbol, l.bit) : "");
    }
    // The variable that a word is a part of, with the select that all of its bits have in common.
    std::string nameOf(const Word& word) const {
        const auto name = nameOf(word[0]);
        auto part = bitName(word[0]).substr(name.size());
        for (const Bit bit : word) {
            const auto other = bitName(bit).substr(name.size());
            const auto ends = [&](const std::string& s, size_t at) {
                return at == s.size() || s[at] == '[' || s[at] == '.';
            };
            size_t same = 0;
            for (size_t i = 0; i <= std::min(part.size(), other.size()); ++i) {
                if (ends(part, i) && ends(other, i))
                    same = i;
                if (i == part.size() || i == other.size() || part[i] != other[i])
                    break;
            }
            part.resize(same);
        }
        return name + part;
    }
    std::string clockName(Bit edge) const {
        return BitGraph::isLeaf(g_.node(edge)) ? bitName(edge) + (edge & 1 ? " falling" : "") : "gated clock";
    }
    // An Opaque leaf, as the subject or object of a sentence.
    std::string partName(Bit leaf) const {
        const auto& l = g_.leafOf(leaf);
        const std::string what = l.what ? l.what : "a clock that is read as data";
        return what + (l.symbol ? " (" + nameOf(leaf) + ")" : "");
    }
    static std::string list(const std::vector<std::string>& names, size_t limit = std::string::npos) {
        std::string out;
        for (size_t i = 0; i < names.size() && i < limit; ++i)
            out += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
        return names.size() > limit ? out + " and others" : out;
    }
    static void addName(std::vector<std::string>& names, const std::string& name) {
        if (std::ranges::find(names, name) == names.end())
            names.push_back(name);
    }

    // ── Graph queries ──

    template <typename T> static bool contains(const std::vector<T>& list, const T& x) {
        return std::ranges::find(list, x) != list.end();
    }
    bool isRegister(Bit x) const { return g_.node(x).kind == BitGraph::Kind::Register; }
    bool isInput(Bit x) const { return g_.node(x).kind == BitGraph::Kind::Input; }
    // An unreachable enable alone says nothing about arbitrary FF values.
    // Require a separate Boolean support check across the whole receiver.
    bool independentAtSettledD() {
        if (query_.payload.empty() || query_.payload.size() > MaxInvariantBits || query_.capture.empty() ||
            query_.capture.size() > MaxTracked ||
            !std::ranges::all_of(query_.payload, [&](Bit x) { return isRegister(x); }))
            return false;
        try {
            for (Bit bit : query_.capture) {
                if (!isRegister(bit))
                    return false;
                const auto support = g_.support(model_.ungated(bit));
                if (!support || std::ranges::any_of(*support, [&](Bit x) {
                        return (!isRegister(x) && !isInput(x)) || contains(query_.payload, x);
                    }))
                    return false;
            }
            return true;
        } catch (const std::exception&) {
            // Optional evidence must not displace the original diagnosis.
            return false;
        }
    }
    // This diagnostic is independent of the reachability budget. Keep
    // the operating levels, but do not infer that a launch is reachable.
    std::shared_ptr<const HoldCheck::ArrivalProbe> inspectArrivals() {
        if (query_.schedule)
            return {};
        try {
            Effort work{128, false};
            for (Bit bit : query_.capture) {
                const Bit root = model_.ungated(bit);
                const auto& cone = coneOf({&root, 1}, work);
                if (cone.size() > 32)
                    continue;
                std::vector<ArrivalInput> inputs;
                for (const auto id : cone) {
                    Bit pin = id << 1;
                    if (!BitGraph::isLeaf(g_.node(pin))) {
                        if (case_nodes_.contains(id) || running_nodes_.contains(id))
                            return {};
                        continue;
                    }
                    if ((!isInput(pin) && !isRegister(pin)) || !g_.leafOf(pin).symbol || selects_.contains(pin))
                        return {};
                    std::optional<bool> level;
                    if (running_.contains(pin))
                        level = running_.at(pin);
                    for (const Held* fixed : {&case_nodes_, &running_nodes_})
                        if (const auto it = fixed->find(id); it != fixed->end()) {
                            if (level && *level != it->second)
                                return {};
                            level = it->second;
                        }
                    const bool split = !level && isRegister(pin) && model_.clocking(pin).edge == from_ &&
                                       !(query_.is_quasi_static && query_.is_quasi_static(g_, {pin}, false));
                    inputs.push_back({pin, clockPath(pin), level, contains(query_.payload, pin), split});
                }
                if (auto probe = probeArrivals(g_, root, cone, inputs)) {
                    probe->dest_bit = clockPath(bit);
                    return probe;
                }
            }
        } catch (const GiveUp&) {
            return {};
        } catch (const std::exception&) {
            return {};
        }
        return {};
    }

    bool isOpaque(Bit x) const { return g_.node(x).kind == BitGraph::Kind::Opaque; }
    bool isTracked(Bit leaf) const { return tracked_set_.contains(leaf); }
    // Input clocks that are declared to tick together count as one.
    Bit clockOf(Bit leaf) {
        const Bit edge = model_.clocking(leaf).edge;
        if (open_gate_ && edge == open_gate_->edge) {
            if (!query_.may_open_gate(*model_.clocking(leaf).block, *model_.clocking(query_.capture.front()).block))
                throw GiveUp{NoTrace, true};
            return open_gate_->source;
        }
        const auto [it, added] = same_clock_.try_emplace(edge, edge);
        if (!added || !isInput(edge))
            return it->second;
        for (const Bit user : clock_users_) {
            const Bit other = model_.clocking(user).edge;
            if ((other & 1) == (edge & 1) &&
                query_.same_clock(*model_.clocking(leaf).block, *model_.clocking(user).block))
                return it->second = other;
        }
        clock_users_.push_back(leaf);
        return edge;
    }
    bool isClock(Bit leaf) const {
        return std::ranges::any_of(same_clock_, [&](auto& c) { return c.first >> 1 == leaf >> 1; });
    }
    struct OpenGate {
        Bit edge, source, pin;
    };

    // With an unlatched AND, changing the enable can create its own edge.
    // Use only the concrete schedule in which it is high even during reset.
    std::optional<OpenGate> openGate() {
        if (same_clock_.empty() || query_.capture.empty() || !query_.may_open_gate)
            return {};
        const Bit source = model_.clocking(query_.capture.front()).edge;
        if ((source & 1) || !isInput(source))
            return {};
        for (const auto& [edge, clock] : same_clock_) {
            const auto& node = g_.node(edge);
            if ((edge & 1) || node.kind != BitGraph::Kind::And || (node.a != source && node.b != source))
                continue;
            const Bit pin = node.a == source ? node.b : node.a;
            if ((pin & 1) || !isInput(pin) || isClock(pin) || isNamed(pin) || isTest(pin) || isFixed(pin))
                continue;
            const auto& input = g_.leafOf(pin);
            if (!query_.is_clock(*input.symbol, input.bit))
                return OpenGate{edge, source, pin};
        }
        return {};
    }
    // Why a register is never followed, so that it can hold any value: mostly that it does not have one clock.
    const char* problemOf(Bit leaf) {
        return model_.startsLate(leaf) ? "an initial value that comes after a delay" : model_.clocking(leaf).problem;
    }
    bool canTrack(Bit leaf) { return !problemOf(leaf); }

    // The nodes a function is built from, operands first. `place_` then has the position of each.
    const std::vector<uint32_t>& coneOf(std::span<const Bit> roots, Effort& work, Word* registers = nullptr) {
        place_.clear();
        cone_.clear();
        auto add = [&](Bit bit) {
            if (place_.try_emplace(bit >> 1, 0).second)
                cone_.push_back(bit >> 1);
        };
        for (const Bit x : roots)
            add(x);
        for (size_t i = 0; i < cone_.size() && cone_.size() <= work.left; ++i) {
            const auto& n = g_.node(cone_[i] << 1);
            if (n.kind == BitGraph::Kind::Constant || BitGraph::isLeaf(n))
                continue;
            for (const Bit x : {n.a, n.b, n.c})
                add(x);
        }
        work.spend(cone_.size());
        if (registers)
            for (const auto id : cone_)
                if (isRegister(id << 1))
                    registers->push_back(id);
        std::ranges::sort(cone_);
        for (uint32_t i = 0; i < cone_.size(); ++i)
            place_.at(cone_[i]) = i;
        return cone_;
    }
    const std::vector<uint32_t>& coneOf(std::span<const Bit> roots) { return coneOf(roots, effort_); }
    const std::vector<uint32_t>& coneOf(Bit root) { return coneOf({&root, 1}); }

    struct Fanin {
        Word leaves;
        bool orderInputs = false;
    };
    const Fanin& faninOf(Bit root) {
        if (const auto it = leaves_.find(root >> 1); it != leaves_.end())
            return it->second;
        Fanin fanin;
        // A tree needs one more leaf per binary gate, two per mux.
        // With no repeated operand a parity check cannot also feed a decoder.
        size_t terms = 1, xors = 0;
        for (const auto id : coneOf(root)) {
            const auto& n = g_.node(id << 1);
            if (BitGraph::isLeaf(n))
                fanin.leaves.push_back(id << 1);
            else if (n.kind != BitGraph::Kind::Constant) {
                terms += n.kind == BitGraph::Kind::Mux ? 2 : 1;
                xors += n.kind == BitGraph::Kind::Xor;
            }
        }
        fanin.orderInputs = fanin.leaves.size() >= 16 && xors >= 2 && terms > fanin.leaves.size();
        return leaves_.emplace(root >> 1, std::move(fanin)).first->second;
    }
    const Word& leavesOf(Bit root) { return faninOf(root).leaves; }

    std::vector<Bit> registersOf(Bit root) {
        if (internal_reset_inactive_.empty() && case_nodes_.empty()) {
            auto out = leavesOf(root);
            std::erase_if(out, [&](Bit x) { return !isRegister(x); });
            return out;
        }
        std::vector<Bit> out;
        std::vector<uint32_t> todo{root >> 1};
        std::unordered_set<uint32_t> seen{root >> 1};
        for (size_t i = 0; i < todo.size(); ++i) {
            const uint32_t node = todo[i];
            effort_.spend(1);
            if (internal_reset_inactive_.contains(node) || case_nodes_.contains(node))
                continue;
            const auto& n = g_.node(node << 1);
            if (n.kind == BitGraph::Kind::Register) {
                out.push_back(node << 1);
                continue;
            }
            if (n.kind == BitGraph::Kind::Constant || BitGraph::isLeaf(n))
                continue;
            for (const Bit x : {n.a, n.b, n.c})
                if (seen.insert(x >> 1).second)
                    todo.push_back(x >> 1);
        }
        return out;
    }

    // The registers that a value is computed from, through logic that is not modelled as well.
    struct Sources {
        bool unknown = false;
        std::unordered_set<Bit> registers;
    };
    const Sources& sourcesOf(Bit x) {
        if (isOpaque(x)) // the bits of one expression are computed from the same signals
            x = alike_.try_emplace(model_.reads(x & ~Bit(1)), x).first->second;
        const auto [it, added] = sources_.try_emplace(x & ~Bit(1));
        auto& out = it->second;
        if (!added)
            return out;
        // Such logic can lead back to itself through another part of a variable.
        Word todo{x};
        std::unordered_set<const Word*> seen;
        while (!todo.empty()) {
            const auto& leaves = leavesOf(todo.back());
            todo.pop_back();
            for (const Bit leaf : leaves)
                if (isRegister(leaf)) {
                    out.registers.insert(leaf);
                } else if (!isInput(leaf)) {
                    const auto* reads = model_.reads(leaf);
                    out.unknown |= !reads;
                    if (reads && seen.insert(reads).second)
                        todo.insert(todo.end(), reads->begin(), reads->end());
                }
        }
        return out;
    }
    bool mayRead(Bit x, const Word& registers) {
        const auto& from = sourcesOf(x);
        return from.unknown || std::ranges::any_of(registers, [&](Bit r) { return from.registers.contains(r); });
    }

    // ── Resets and start values ──

    struct Settled {
        std::unordered_map<Bit, bool> known;
        std::unordered_map<Bit, bool> seen; // whether for its value, not only for when a clock runs
        std::set<std::pair<Bit, Bit>> sure; // clocks that run, each with a condition that holds at some of its edges
    };

    // Follow only the operands needed for a three-valued result. In
    // particular, a reset mux need not expand its inactive data cone.
    static constexpr uint32_t UnknownLevel = 2;
    std::optional<bool> constantOf(Bit root, const Held& held, const std::unordered_map<Bit, bool>& known,
                                   const BitGraph* graph = nullptr) {
        constexpr uint32_t Unknown = UnknownLevel, Pending = 3;
        // Reuse the cone scratch as a DFS stack and a per-call value cache.
        // The caller can change even one register between evaluations.
        place_.clear();
        cone_.clear();
        auto get = [&](Bit x) {
            const auto it = place_.find(x >> 1);
            if (it == place_.end()) {
                effort_.spend(1);
                cone_.push_back(x >> 1);
                return Pending;
            }
            return it->second == Unknown ? Unknown : it->second ^ (x & 1);
        };
        auto evaluate = [&](uint32_t index) -> uint32_t {
            if (const auto it = held.find(index); it != held.end())
                return it->second;
            const auto& n = (graph ? *graph : g_).node(index << 1);
            if (n.kind == BitGraph::Kind::Constant)
                return 0;
            if (BitGraph::isLeaf(n)) {
                if (n.kind == BitGraph::Kind::Register)
                    if (const auto it = known.find(index << 1); it != known.end())
                        return it->second;
                return Unknown;
            }
            const auto a = get(n.a);
            if (a == Pending)
                return Pending;
            if (n.kind == BitGraph::Kind::And && !a)
                return 0;
            if (n.kind == BitGraph::Kind::Xor && a == Unknown)
                return Unknown;
            if (n.kind == BitGraph::Kind::Mux && a != Unknown)
                return get(a ? n.b : n.c);
            const auto b = get(n.b);
            if (b == Pending)
                return Pending;
            if (n.kind == BitGraph::Kind::And)
                return b == 0 ? 0 : std::max(a, b);
            if (n.kind == BitGraph::Kind::Xor)
                return b == Unknown ? Unknown : a ^ b;
            // An unknown selector still yields a constant if both arms agree.
            if (b == Unknown)
                return Unknown;
            const auto c = get(n.c);
            return c == Pending || b == c ? c : Unknown;
        };
        get(root);
        while (!cone_.empty()) {
            const auto index = cone_.back();
            const auto value = evaluate(index);
            if (value != Pending) {
                place_.emplace(index, value);
                cone_.pop_back();
            }
        }
        const auto value = get(root);
        return value == Unknown ? std::nullopt : std::optional(value == 1);
    }

    // The decision diagram of a function, from what `leaf` returns for each of its leaves.
    template <typename F> Fn functionOf(Bdd& bdd, Bit root, F&& leaf) {
        const auto& cone = coneOf(root);
        std::vector<Fn> values(cone.size());
        auto get = [&](Bit x) { return values[place_.at(x >> 1)] ^ (x & 1); };
        for (size_t i = 0; i < cone.size(); ++i) {
            const auto& n = g_.node(cone[i] << 1);
            if (BitGraph::isLeaf(n))
                values[i] = leaf(cone[i] << 1);
            else if (n.kind == BitGraph::Kind::And)
                values[i] = bdd.both(get(n.a), get(n.b));
            else if (n.kind == BitGraph::Kind::Xor)
                values[i] = bdd.differ(get(n.a), get(n.b));
            else if (n.kind == BitGraph::Kind::Mux)
                values[i] = bdd.ite(get(n.a), get(n.b), get(n.c));
        }
        return get(root);
    }

    bool isActive(Bit leaf, const Held& held, const std::unordered_map<Bit, bool>& known) {
        return std::ranges::any_of(model_.clocking(leaf).controls,
                                   [&](Bit c) { return constantOf(c, held, known) == true; });
    }
    // What decides when a clock has its edges, through registers that have not settled as well.
    std::unordered_set<Bit> behindClock(Bit clock, const Settled& out) {
        std::unordered_set<Bit> seen;
        std::vector<Bit> todo{clock};
        while (!todo.empty()) {
            const auto& leaves = leavesOf(todo.back());
            todo.pop_back();
            effort_.spend(leaves.size());
            for (const Bit x : leaves)
                if (seen.insert(x).second && isRegister(x) && canTrack(x) && !out.known.contains(x)) {
                    std::ranges::copy(inputsOf(x), std::back_inserter(todo));
                    todo.push_back(model_.clocking(x).edge);
                }
        }
        return seen;
    }
    // Whether some values of the inputs make a function 1 at an edge of `clock`, or without one at any time,
    // whatever the registers hold that have not settled. That can take more edges of the clock on which these
    // registers run. An input cannot be chosen if it decides when that clock runs, or if it selects a reset
    // and so keeps its value.
    bool canSet(Bit root, std::optional<Bit> clock, const Held& held, const Settled& out) {
        if (const auto value = constantOf(root, held, out.known))
            return *value;
        try {
            Bdd bdd(effort_, std::min(query_.bdd_nodes, MaxGateNodes));
            std::vector<Bit> leaves;
            auto function = [&](Bit of) {
                return functionOf(bdd, of, [&](Bit x) {
                    if (const auto it = held.find(x >> 1); it != held.end())
                        return Fn(it->second);
                    if (const auto it = out.known.find(x); it != out.known.end())
                        return Fn(it->second);
                    const auto at = size_t(std::ranges::find(leaves, x) - leaves.begin());
                    if (at == leaves.size())
                        leaves.push_back(x);
                    return bdd.variable(uint32_t(at));
                });
            };
            const Fn set = function(root);
            // What the registers hold after the next edge of the first one's clock. Others can change at any time.
            std::vector<Fn> next;
            std::optional<Bit> common;
            for (size_t i = 0; i < leaves.size(); ++i) {
                const Bit x = leaves[i];
                next.push_back(None);
                if (leaves.size() > MaxGateReads || !isRegister(x) || !canTrack(x))
                    continue;
                const auto& clocking = model_.clocking(x);
                const Bit edge = clocking.edge;
                if (common.value_or(edge) == edge && clock.value_or(edge) >> 1 == edge >> 1 && runs(edge, held, out) &&
                    std::ranges::all_of(clocking.controls,
                                        [&](Bit c) { return constantOf(c, held, out.known) == false; })) {
                    common = edge;
                    next.back() = function(model_.next(x));
                }
            }
            std::unordered_set<Bit> timing;
            if (clock || common)
                timing = behindClock(clock ? *clock : *common, out);
            std::vector<bool> chosen, free;
            for (size_t i = 0; i < leaves.size(); ++i) {
                const bool kept = selects_.contains(leaves[i]);
                chosen.push_back(isInput(leaves[i]) && !kept && !timing.contains(leaves[i]));
                free.push_back(!chosen[i] && !kept && next[i] == None);
            }
            Fn reached = False;
            for (size_t steps = 0; steps < MaxGateSteps; ++steps) {
                const Fn before = bdd.either(set, steps ? bdd.compose(reached, next) : False);
                const Fn more = bdd.either(reached, bdd.forall(bdd.exists(before, chosen), free));
                if (more == True || more == reached)
                    return more == True;
                reached = more;
            }
        } catch (const GiveUp&) { // too large a function
        }
        return false;
    }
    bool runs(Bit edge, const Held& held, const Settled& out) const {
        return isInput(edge) ? !held.contains(edge >> 1) : out.sure.contains({edge, BitGraph::True});
    }

    // A clock mux can pull a large unrelated cone into settle(). Try to
    // rule out a reset candidate even assuming all clocks run and
    // registers outside a small slice can settle to either value.
    bool maySettle(const Word& open, size_t roots, const Held& held, const Settled& out, Effort& work) {
        // Two lanes per register let us try both values of its own Q
        // in one pass over the shared logic. Other lanes see only the
        // constants this register could already have loaded.
        using Mask = uint64_t;
        constexpr Mask All = ~Mask(0);
        struct Possible {
            Mask zero = 0, one = 0;
        };
        std::map<Bit, Possible> local;
        Word flops, next;
        size_t required = 0;
        for (size_t i = 0; i < open.size() && flops.size() < MaxProbeFlops; ++i) {
            const Bit x = open[i];
            if (!out.seen.at(x) || out.known.contains(x) || local.contains(x) ||
                model_.clocking(x).gate != BitGraph::True)
                continue;
            if (i < roots)
                ++required;
            const size_t shift = 2 * flops.size();
            local.emplace(x, Possible{Mask(1) << shift, Mask(2) << shift});
            flops.push_back(x);
            next.push_back(model_.ungated(x));
        }
        if (!required)
            return true;

        const auto& cone = coneOf(next, work);
        std::vector<Possible> values(cone.size());
        auto get = [&](Bit x) {
            auto v = values[place_.at(x >> 1)];
            if (x & 1)
                std::swap(v.zero, v.one);
            return v;
        };
        for (;;) {
            work.spend(cone.size());
            for (size_t i = 0; i < cone.size(); ++i) {
                const Bit x = cone[i] << 1;
                const auto& n = g_.node(x);
                auto& v = values[i];
                if (const auto it = held.find(cone[i]); it != held.end())
                    v = it->second ? Possible{0, All} : Possible{All, 0};
                else if (n.kind == BitGraph::Kind::Constant)
                    v.zero = All;
                else if (n.kind == BitGraph::Kind::Register) {
                    const auto found = local.find(x);
                    v = found == local.end() ? Possible{All, All} : found->second;
                } else if (!BitGraph::isLeaf(n)) {
                    const auto a = get(n.a), b = get(n.b);
                    if (n.kind == BitGraph::Kind::And)
                        v = {a.zero | b.zero, a.one & b.one};
                    else if (n.kind == BitGraph::Kind::Xor)
                        v = {(a.zero & b.zero) | (a.one & b.one), (a.zero & b.one) | (a.one & b.zero)};
                    else {
                        const auto c = get(n.c);
                        auto mux = [&](Mask yes, Mask no) { return (a.one & yes) | (a.zero & no) | (yes & no); };
                        v = {mux(b.zero, c.zero), mux(b.one, c.one)};
                    }
                }
            }
            // Each constant learned by settle() follows from earlier
            // constants and must work for both initial values of Q.
            bool changed = false, complete = true;
            for (size_t i = 0; i < flops.size(); ++i) {
                const Mask both = Mask(3) << (2 * i);
                const auto v = get(next[i]);
                auto& known = local.at(flops[i]);
                auto learn = [&](Mask& seen, Mask possible) {
                    if (seen != All && (possible & both) == both) {
                        seen = All;
                        changed = true;
                    }
                };
                learn(known.zero, v.zero);
                learn(known.one, v.one);
                if (i < required && known.zero != All && known.one != All)
                    complete = false;
            }
            if (complete || !changed)
                return complete;
        }
    }

    bool rulesOutReset(const Word& open, size_t roots, const Held& held, const Settled& out) {
        const size_t budget = std::min(MaxResetProbe, effort_.left / 2);
        Effort work{budget, false};
        bool excluded = false;
        try {
            excluded = !maySettle(open, roots, held, out, work);
        } catch (const GiveUp&) {
            work.left = 0; // an incomplete pass cannot exclude a reset
        }
        effort_.spend(budget - work.left);
        return excluded;
    }

    // The values that registers come to while the nodes in `held` keep theirs, whatever they start with. A flop
    // without a reset settles through the few it reads. One behind a clock gate needs an edge that the gate
    // passes, or it has to hold the value already. Inputs can open a gate, but not while they stop its clock.
    // With requireAll, only the caller's all-known test can use the partial result.
    void settle(const std::vector<Bit>& roots, const Held& held, Settled& out, bool requireAll = false) {
        std::vector<Bit> open;
        std::set<std::pair<Bit, Bit>> unsure;
        auto isSure = [&](std::pair<Bit, Bit> x, auto&& check) {
            if (out.sure.contains(x))
                return true;
            if (unsure.contains(x))
                return false;
            const bool sure = check();
            (sure ? out.sure : unsure).insert(x);
            return sure;
        };
        auto loaded = [&](Bit leaf) -> std::optional<bool> {
            Bit next = model_.ungated(leaf);
            if (!isActive(leaf, held, out.known)) {
                const Bit edge = model_.clocking(leaf).edge, gate = model_.clocking(leaf).gate;
                const auto toggles = [&] { return canSet(edge, {}, held, out) && canSet(edge ^ 1, {}, held, out); };
                if (!runs(edge, held, out) && (isInput(edge) || !isSure({edge, BitGraph::True}, toggles)))
                    return std::nullopt;
                if (gate != BitGraph::True && !isSure({edge, gate}, [&] { return canSet(gate, edge, held, out); }))
                    next = model_.next(leaf);
            }
            auto value = constantOf(next, held, out.known);
            if (!value && contains(leavesOf(next), leaf)) { // it can load the same value whatever it holds
                out.known[leaf] = false;
                value = constantOf(next, held, out.known);
                out.known[leaf] = true;
                if (value != constantOf(next, held, out.known))
                    value.reset();
                out.known.erase(leaf);
            }
            return value;
        };
        auto visit = [&](Bit leaf, bool value) {
            if (!canTrack(leaf))
                return;
            const auto [it, added] = out.seen.try_emplace(leaf, value);
            if (added || (value && !std::exchange(it->second, true)))
                open.push_back(leaf);
        };
        for (const Bit root : roots)
            visit(root, true);
        const size_t initial = open.size();
        bool generated = false;
        for (size_t i = 0; i < open.size(); ++i) {
            if (i == initial && requireAll && generated && open.size() > initial + 1 &&
                rulesOutReset(open, initial, held, out))
                return;
            const Bit leaf = open[i];
            if (out.known.contains(leaf))
                continue;
            if (const auto value = loaded(leaf)) {
                out.known.emplace(leaf, *value);
                continue;
            }
            const Bit next = model_.ungated(leaf), edge = model_.clocking(leaf).edge;
            // Only try the local check for a register-driven clock and a
            // data cone whose first layer can fit in the mask.
            bool fits = false;
            for (const Bit x : {next, edge, model_.clocking(leaf).gate})
                if (const auto reads = registersOf(x); reads.size() <= MaxResetReads) {
                    if (requireAll && i < initial) {
                        if (x == next)
                            fits = reads.size() <= MaxProbeFlops;
                        if (x == edge && !reads.empty() && fits)
                            generated = true;
                    }
                    for (const Bit read : reads)
                        visit(read, x == next && out.seen.at(leaf));
                }
        }
        for (size_t before = 0; before != out.known.size() + out.sure.size();) {
            before = out.known.size() + out.sure.size();
            unsure.clear();
            for (const Bit leaf : open)
                if (!out.known.contains(leaf))
                    if (const auto value = loaded(leaf))
                        out.known.emplace(leaf, *value);
        }
    }

    // The inputs that a register follows through flops alone, as in a synchronizer of a reset.
    // Nothing for one with a state of its own, or one that reads such a register.
    // shortcut: a chain of more than MaxStages flops counts as a state, raise it if one delays a reset
    const std::optional<Word>& pinsOf(Bit x, size_t depth = 0) {
        static const std::optional<Word> none;
        if (!isRegister(x) || !canTrack(x))
            return none;
        const auto [it, added] = pins_.try_emplace(x); // nothing while it is open, as in a loop
        auto& out = it->second;
        if (!added)
            return out;
        const auto& reads = leavesOf(model_.ungated(x));
        if (depth > MaxStages || contains(reads, x))
            return out;
        Word pins;
        for (const Bit from : reads) {
            if (isInput(from)) {
                pins.push_back(from);
                continue;
            }
            const auto& more = pinsOf(from, depth + 1);
            if (!more)
                return out;
            effort_.spend(more->size());
            pins.insert(pins.end(), more->begin(), more->end());
        }
        std::ranges::sort(pins);
        pins.erase(std::ranges::unique(pins).begin(), pins.end());
        return out = std::move(pins);
    }

    // The level at which an input alone brings to a constant every register in
    // view that runs on a clock it acts on, or on one that is timed against it.
    // The payload and flops that copy another register do not count: they are
    // often left without a reset. They decide only as long as nothing else is in
    // view. With `defined`, neither does a register that no reset or initial value
    // defines, such as a buffer, or one that only follows inputs. An input that
    // clears only one end of the transfer is no reset if the nodes in `held`
    // settle the same registers.
    std::optional<bool> resetLevel(Bit input, const Settled* defined, const Held& held = {},
                                   std::optional<bool> asserted = {}) {
        // At once, or through flops that only delay it.
        auto actsOn = [&](Bit bit) {
            return !pinsOf(bit) && std::ranges::any_of(leavesOf(model_.ungated(bit)), [&](Bit x) {
                const auto& pins = pinsOf(x);
                return x == input || (pins && std::ranges::binary_search(*pins, input));
            });
        };
        auto &payload = transfers_[0].payload, &capture = transfers_[0].capture;
        std::map<Bit, Bit> clocks; // each with a register
        // An empty view tests the payload and capture directly, on every clock.
        if (!view_.empty())
            for (const auto* word : {&view_, &payload, &capture, &word_, &capture_})
                for (const Bit bit : *word)
                    if (!clocks.contains(clockOf(bit)) && actsOn(bit))
                        clocks.emplace(clockOf(bit), bit);
        auto runsOnOne = [&](Bit bit) {
            return std::ranges::any_of(clocks, [&](const auto& clock) {
                return clock.first >> 1 == clockOf(bit) >> 1 ||
                       query_.synchronous(*model_.clocking(clock.second).block, *model_.clocking(bit).block);
            });
        };
        auto copied = [&](Bit bit) -> std::optional<Bit> { // while its own reset is inactive
            Word from = leavesOf(model_.ungated(bit));
            std::erase_if(from, [&](Bit x) { return isInput(x) || pinsOf(x) || drivesControl(x, bit); });
            return from.size() == 1 && isRegister(from[0]) && from[0] != bit ? std::optional(from[0]) : std::nullopt;
        };
        // The word of the payload can hold the request as well, which a flop of another clock samples.
        auto isRequest = [&](Bit bit) {
            return std::ranges::any_of(view_, [&](Bit x) { return clockOf(x) != clockOf(bit) && copied(x) == bit; });
        };
        auto counts = [&](Bit bit) {
            if (isRegister(model_.ungated(bit)) || (contains(payload, bit) && !isRequest(bit)))
                return false;
            return !defined || ((defined->known.contains(bit) || model_.initial(bit)) && !pinsOf(bit) &&
                                (actsOn(bit) || !copied(bit)));
        };
        std::vector<Bit> registers;
        for (const Bit bit : view_)
            if (runsOnOne(bit) && counts(bit))
                registers.push_back(bit);
        if (view_.empty())
            for (const auto* word : {&payload_, &capture_})
                registers.insert(registers.end(), word->begin(), word->end());
        auto settles = [&](const Held& nodes) {
            Settled values;
            settle(registers, nodes, values, true);
            return std::ranges::all_of(registers, [&](Bit r) { return values.known.contains(r); });
        };
        auto isInView = [&](Bit clock) {
            return std::ranges::any_of(view_, [&](Bit bit) { return clockOf(bit) == clock; });
        };
        // An asynchronous pin must settle the transfer at the level that
        // asserts the control. Only then can its opposite disqualify it.
        const bool first = asserted.value_or(false);
        const bool settlesFirst = settles({{input >> 1, first}});
        if (asserted && !settlesFirst)
            return std::nullopt;
        if (settlesFirst == settles({{input >> 1, !first}}))
            return std::nullopt;
        if (!std::ranges::all_of(view_, runsOnOne) && isInView(from_) && isInView(to_) && settles(held))
            return std::nullopt;
        return settlesFirst ? first : !first;
    }

    // The level of an input that brings more of the registers in view to a constant,
    // at once or through the flops that sample the input.
    std::optional<bool> clearLevel(Bit input) {
        ptrdiff_t cleared[2];
        for (const bool level : {false, true}) {
            Settled values;
            settle(view_, {{input >> 1, level}}, values);
            cleared[level] = std::ranges::count_if(view_, [&](Bit bit) { return values.known.contains(bit); });
        }
        return cleared[0] == cleared[1] ? std::nullopt : std::optional(cleared[1] > cleared[0]);
    }

    // Whether an input is named or declared as a reset.
    bool isNamed(Bit input, bool level) const {
        const auto& l = g_.leafOf(input);
        return query_.is_reset(*l.symbol, l.bit, level);
    }
    bool isNamed(Bit input) const { return isNamed(input, false) || isNamed(input, true); }
    bool isTest(Bit input) const { return query_.is_test(*g_.leafOf(input).symbol, g_.leafOf(input).bit); }

    // Finds the resets again in each round, as more registers have come into
    // view: the tracked ones, and those that one without a reset, such as a
    // synchronizer, takes its start value from.
    void readResets() {
        view_ = tracked_;
        for (int pass = 0; pass < 3; ++pass) {
            findResets();
            std::set<Bit> origins;
            for (const auto& [leaf, value] : starts_.seen)
                if (value && !tracked_set_.contains(leaf))
                    origins.insert(leaf);
            Word view = tracked_;
            view.insert(view.end(), origins.begin(), origins.end());
            if (view == view_)
                return;
            view_ = std::move(view);
        }
    }

    // Finds the inputs that reset the registers in view. They are active before
    // the start and inactive after it. An input that only clears some of the
    // registers can also be pulsed during a transfer, so it stays free.
    void findResets() {
        resets_ = Bdd(effort_, query_.bdd_nodes);
        reset_leaves_.clear();
        reset_levels_.clear();
        forced_off_.clear();
        running_.clear();
        by_name_.clear();
        running_nodes_ = case_nodes_;
        // Evidence is cumulative over all lanes and prerequisite checks.
        // The reset phase itself belongs only to this search.
        bool hasInternalReset = false;
        const auto selected = std::exchange(selects_, {});
        late_.clear();
        settled_.clear();
        std::vector<Bit> controls;
        for (const auto* word : {&payload_, &capture_, &view_})
            for (const Bit bit : *word)
                for (const Bit control : model_.clocking(bit).controls)
                    if (!BitGraph::isConstant(control) && !contains(controls, control))
                        controls.push_back(control);
        const auto own = controls.size(); // the other ones only show more of the resets that have a name
        std::ranges::copy_if(other_controls_, std::back_inserter(controls),
                             [&](Bit control) { return !contains(controls, control); });

        Held held = case_nodes_;
        Held combinedActive = case_nodes_, combinedInactive = case_nodes_;
        for (const auto& [node, val] : internal_reset_active_)
            combinedActive.try_emplace(node, val);
        for (const auto& [node, val] : internal_reset_inactive_)
            combinedInactive.try_emplace(node, val);

        auto recordAssumedInCone = [&](Bit root) {
            if (internal_reset_inactive_.empty() && case_nodes_.empty())
                return;
            std::vector<uint32_t> todo{root >> 1};
            std::unordered_set<uint32_t> seen{root >> 1};
            for (size_t i = 0; i < todo.size(); ++i) {
                const uint32_t node = todo[i];
                effort_.spend(1);
                bool cut = false;
                if (const auto it = internal_reset_index_.find(node); it != internal_reset_index_.end()) {
                    hasInternalReset = true;
                    used_internal_resets_.insert(it->second);
                    held[node] = internal_reset_active_.at(node);
                    running_nodes_[node] = internal_reset_inactive_.at(node);
                    cut = true;
                }
                if (const auto it = case_node_index_.find(node); it != case_node_index_.end()) {
                    used_case_nodes_.insert(it->second);
                    cut = true;
                }
                if (cut)
                    continue;
                const auto& n = g_.node(node << 1);
                if (n.kind == BitGraph::Kind::Constant || BitGraph::isLeaf(n))
                    continue;
                for (const Bit x : {n.a, n.b, n.c})
                    if (seen.insert(x >> 1).second)
                        todo.push_back(x >> 1);
            }
        };

        // By input: whether it can assert a control when it is low, and when it is high.
        std::map<Bit, std::array<bool, 2>> asserts;
        std::vector<Fn> functions(controls.size(), None);
        for (size_t i = 0; i < controls.size(); ++i) {
            if ((!internal_reset_inactive_.empty() || !case_nodes_.empty()) &&
                constantOf(controls[i], combinedInactive, {}) == false) {
                forced_off_.insert(controls[i]);
                if (constantOf(controls[i], combinedActive, {}) == true)
                    held[controls[i] >> 1] = !(controls[i] & 1);
                recordAssumedInCone(controls[i]);
                continue;
            }
            const Fn f = functions[i] = resetFunction(controls[i]);
            for (const auto level : resets_.support(f)) {
                const Bit leaf = reset_leaves_[level];
                if (!isInput(leaf) || (i >= own && (!isNamed(leaf) || asserts.contains(leaf))))
                    continue;
                Fn at[2];
                for (const bool value : {false, true}) {
                    std::vector<Fn> by(reset_leaves_.size(), None);
                    by[level] = Fn(value);
                    at[value] = resets_.compose(f, by);
                }
                const bool low = resets_.both(at[0], at[1] ^ 1) != False;
                const bool high = resets_.both(at[1], at[0] ^ 1) != False;
                if (!low || !high)
                    asserts[leaf][high] = true;
                else if (i < own)
                    selects_.insert(leaf); // selects a reset, as a test mode does
            }
        }
        // While the design is in reset, all of its resets are active, and so are the controls that
        // they assert. A pin that blocks resets keeps one level for good.
        auto add = [&](const std::vector<Bit>& pins, bool block = false) {
            for (const Bit x : pins) {
                running_[x] = asserts[x][block];
                held[x >> 1] = asserts[x][1];
            }
            std::vector<Fn> idle, on;
            for (const Bit leaf : reset_leaves_) {
                const auto it = running_.find(leaf);
                idle.push_back(it != running_.end() ? Fn(it->second) : None);
                on.push_back(it != running_.end() ? Fn(held.at(leaf >> 1)) : None);
            }
            for (size_t i = 0; i < controls.size(); ++i) {
                if (functions[i] == None)
                    continue;
                if (resets_.compose(functions[i], idle) == False)
                    forced_off_.insert(controls[i]);
                if (resets_.compose(functions[i], on) == True)
                    held[controls[i] >> 1] = !(controls[i] & 1);
            }
        };
        // Whether all that a pin does is to switch off controls that the resets assert, as a scan mode can.
        auto blocks = [&](Bit pin) {
            return std::ranges::all_of(controls | std::views::take(own), [&](Bit control) {
                if (!contains(leavesOf(control), pin))
                    return true;
                Held in = held;
                in[pin >> 1] = asserts[pin][0];
                if (constantOf(control, in, {}) != false)
                    return false;
                in[pin >> 1] = asserts[pin][1];
                Settled values;
                settle(registersOf(control), in, values);
                return constantOf(control, in, values.known) == true &&
                       constantOf(control, {{pin >> 1, asserts[pin][1]}}, {}) != true;
            });
        };
        holdTestPins(held);
        for (const auto& [pin, value] : running_) {
            asserts.erase(pin);
            selects_.erase(pin);
        }
        std::vector<Bit> resets, others;
        for (const auto& [input, levels] : asserts) {
            if (isNamed(input) && levels[0] && levels[1])
                throw GiveUp{"The asynchronous resets are never all inactive."};
            if (levels[0] != levels[1])
                (isNamed(input) ? resets : others).push_back(input);
        }
        add(resets);
        std::vector<Bit> blocking;
        std::ranges::copy_if(others, std::back_inserter(blocking), blocks);
        add(blocking, true);
        // Another pin is a reset if these leave a register to it, or if it drops the transfer as a whole.
        phase_ = "reset_candidate";
        std::erase_if(others,
                      [&](Bit x) { return contains(blocking, x) || !resetLevel(x, nullptr, held, asserts[x][1]); });
        phase_ = "reset";
        add(others);
        std::vector<Bit> synchronous;
        for (const Bit bit : view_)
            for (const Bit x : leavesOf(model_.ungated(bit)))
                if (isInput(x) && !isFixed(x) && isNamed(x) && !contains(synchronous, x))
                    synchronous.push_back(x);
        if (!synchronous.empty()) {
            Held cleared = held;
            Settled defined;
            for (const Bit x : synchronous)
                if (const auto level = clearLevel(x); level && isNamed(x, *level))
                    cleared[x >> 1] = *level;
            settle(view_, cleared, defined);
            for (const Bit x : synchronous)
                if (const auto level = resetLevel(x, &defined); level && isNamed(x, *level)) {
                    running_[x] = !*level;
                    held[x >> 1] = *level;
                    by_name_.insert(x);
                }
        }
        if (!internal_reset_inactive_.empty() || !case_nodes_.empty()) {
            for (const auto* word : {&payload_, &capture_, &view_})
                for (const Bit bit : *word) {
                    recordAssumedInCone(model_.ungated(bit));
                    recordAssumedInCone(model_.clocking(bit).gate);
                }
        }
        if (open_gate_) {
            const Bit pin = open_gate_->pin;
            if (isFixed(pin) || isClock(pin) || asserts.contains(pin))
                throw GiveUp{NoTrace, true};
            running_[pin] = held[pin >> 1] = true;
        }
        const bool hasInputReset = !std::ranges::all_of(
            running_, [&](const auto& pin) { return held.at(pin.first >> 1) == pin.second; });
        if (!hasInputReset && !hasInternalReset)
            held.clear(); // only test pins or mode assumptions, which define no reset phase
        if (held != held_in_reset_ || selects_ != selected) {
            held_in_reset_ = std::move(held);
            starts_ = {};
        }
        settle(tracked_, held_in_reset_, starts_);
    }

    // A test pin that can open clock gates keeps the level that leaves them to their other enables.
    void holdTestPins(Held& held) {
        for (const auto* word : {&payload_, &capture_, &view_})
            for (const Bit bit : *word)
                for (const auto& [latch, open] : model_.clocking(bit).latches)
                    for (const bool level : {false, true}) {
                        Held off;
                        for (const Bit x : leavesOf(open))
                            if (isInput(x) && isTest(x))
                                off[x >> 1] = level;
                        if (off.empty() || constantOf(open, off, {}))
                            continue;
                        for (const auto& [node, value] : off)
                            running_[node << 1] = held[node] = value;
                        break;
                    }
    }

    Fn resetFunction(Bit root) {
        return functionOf(resets_, root, [&](Bit x) {
            const auto [it, added] = reset_levels_.try_emplace(x, uint32_t(reset_leaves_.size()));
            if (added)
                reset_leaves_.push_back(x);
            return resets_.variable(it->second);
        });
    }

    // The declared value of a register, or the one that an asynchronous control gives it at once.
    // With `zero`, the registers that drive the control are 0 if nothing defines them.
    std::optional<bool> atPowerUp(Bit leaf, bool zero = false) {
        if (isInput(leaf)) // a pin that selects a reset is a state as well
            return std::nullopt;
        for (const Bit control : model_.clocking(leaf).controls) {
            std::unordered_map<Bit, bool> known;
            for (const Bit x : leavesOf(control))
                if (isRegister(x) && model_.clocking(x).controls.empty())
                    if (const auto value = model_.initial(x); value || zero)
                        known[x] = value.value_or(false);
            if (constantOf(control, {}, known) == true)
                return constantOf(model_.next(leaf), {}, known);
        }
        return model_.initial(leaf);
    }

    struct Convergence {
        bool value;
        size_t ticks;
    };
    // Start every flop free except those forced asynchronously. In a closed
    // group a constant after N edges holds on every later edge as well.
    std::optional<Convergence> afterResetEdges(Bit leaf, const Held& forced) {
        const Bit edge = model_.clocking(leaf).edge;
        if (!isInput(edge) || held_in_reset_.contains(edge >> 1))
            return {};
        Bdd bdd(effort_, std::min(query_.bdd_nodes, MaxGateNodes));
        Word state{leaf};
        std::vector<Fn> next;
        for (size_t i = 0; i < state.size(); ++i) {
            const Bit bit = state[i];
            if (!isRegister(bit) || !canTrack(bit))
                return {};
            const auto& clock = model_.clocking(bit);
            if (clock.edge != edge || clock.gate != BitGraph::True || !clock.controls.empty() ||
                clock.runs != BitGraph::True)
                return {};
            next.push_back(functionOf(bdd, model_.ungated(bit), [&](Bit x) {
                if (auto it = forced.find(x >> 1); it != forced.end())
                    return Fn(it->second);
                const auto at = size_t(std::ranges::find(state, x) - state.begin());
                if (at >= MaxGateReads)
                    throw GiveUp{TooManyStates};
                if (at == state.size())
                    state.push_back(x);
                return bdd.variable(uint32_t(at));
            }));
        }
        Fn value = bdd.variable(0);
        for (size_t ticks = 1; ticks <= MaxGateSteps; ++ticks) {
            value = bdd.compose(value, next);
            if (value == False || value == True)
                return Convergence{value == True, ticks};
            if (value == bdd.variable(0))
                break;
        }
        return {};
    }

    std::optional<bool> startOf(Bit leaf) {
        // Without any reset the design starts at power-up, before anything settles.
        if (held_in_reset_.empty())
            return atPowerUp(leaf);
        if (const auto it = converged_.find(leaf); it != converged_.end())
            return it->second.value;
        const auto it = starts_.known.find(leaf);
        return it != starts_.known.end() ? std::optional(it->second) : std::nullopt;
    }

    // Whether the resets give a register its value at once, without a clock edge.
    bool isReset(Bit leaf) {
        return isActive(leaf, held_in_reset_, {}) && constantOf(model_.next(leaf), held_in_reset_, {});
    }

    // Records what the outcome of the current round depends on.
    void noteAssumptions() {
        for (const auto& [input, value] : running_) {
            const auto in_reset = held_in_reset_.find(input >> 1);
            const bool blocks = in_reset == held_in_reset_.end() || in_reset->second == value;
            addName(blocks                     ? chosen_[2 + value]
                    : by_name_.contains(input) ? named_resets_
                                               : resets_off_,
                    bitName(input));
            if ((!open_gate_ || input != open_gate_->pin) && !isNamed(input, !value) && !isTest(input))
                addName(isNamed(input) ? opposite_resets_ : unnamed_resets_, bitName(input));
        }
        for (const auto& v : variables_) {
            if (v.kind == Kind::State && isInput(v.leaf))
                addName(kept_, bitName(v.leaf));
            if (v.kind != Kind::State || !startOf(v.leaf))
                continue;
            if (const auto it = converged_.find(v.leaf); it != converged_.end()) {
                auto& ticks = reset_edges_[model_.clocking(v.leaf).edge];
                ticks = std::max(ticks, it->second.ticks);
            }
            if (held_in_reset_.empty())
                initial_values_ = true;
            else if (!isReset(v.leaf))
                addName(settling_, nameOf(v.leaf));
        }
    }
    // The same for what the trace needs of the start.
    void noteStarts() {
        for (const auto& [leaf, value, settled] : needed_)
            if (settled)
                addName(settling_, nameOf(leaf));
            else if (held_in_reset_.empty() && atPowerUp(leaf))
                initial_values_ = true;
            else
                addName(chosen_[2 * isInput(leaf) + value], bitName(leaf));
    }
    // What the outcome needs of pins that no name or declaration makes a reset at the level at which they act.
    std::string inactivePins(const std::string& what) const {
        std::string out;
        if (!unnamed_resets_.empty())
            out += " The " + what + " assumes that " + list(unnamed_resets_) +
                   (unnamed_resets_.size() == 1 ? ", which is not named or declared as a reset, stays inactive."
                                                : ", which are not named or declared as resets, stay inactive.");
        if (!opposite_resets_.empty())
            out += " The " + what + " assumes that " + list(opposite_resets_) +
                   (opposite_resets_.size() == 1
                        ? ", which is named or declared as a reset at the other level, stays inactive."
                        : ", which are named or declared as resets at the other level, stay inactive.");
        return out;
    }
    std::string duration(Bit edge, size_t ticks) const {
        return "at least " + std::to_string(ticks) + " " + clockName(edge) + (ticks == 1 ? " edge" : " edges");
    }
    std::vector<std::string> assumptions() const {
        std::vector<std::string> out;
        if (resets_off_.size() == 1)
            out.push_back(resets_off_[0] + " stays inactive after the start.");
        if (resets_off_.size() > 1)
            out.push_back(list(resets_off_) + " stay inactive after the start, and none of them is asserted alone.");
        if (named_resets_.size() == 1)
            out.push_back(named_resets_[0] + " is a synchronous reset and stays inactive after the start.");
        if (named_resets_.size() > 1)
            out.push_back(list(named_resets_) + " are synchronous resets and stay inactive after the start.");
        if (!settling_.empty())
            out.push_back("The reset lasts until " + list(settling_, 4) + " settle" +
                          (settling_.size() == 1 ? "s" : "") + ".");
        for (const auto& [edge, ticks] : reset_edges_)
            out.push_back("The reset covers " + duration(edge, ticks) + ".");
        if (initial_values_)
            out.push_back("The registers start at their declared initial values.");
        if (!kept_.empty())
            out.push_back(list(kept_) + (kept_.size() == 1 ? " selects a reset and does" : " select a reset and do") +
                          " not change.");
        for (size_t i = 0; i < chosen_.size(); ++i)
            if (const auto& names = chosen_[i]; !names.empty())
                out.push_back(list(names) + (i < 2 ? " start" : " stay") + (names.size() == 1 ? "s" : "") + " at " +
                              std::to_string(i % 2) + ".");
        for (const size_t idx : used_internal_resets_) {
            const auto& r = query_.declared_resets[idx];
            out.push_back(std::string("SGDC ") + (r.synchronous ? "synchronous " : "") + "reset " + r.name +
                          " is active during reset and stays inactive after the start.");
        }
        for (const size_t idx : used_case_nodes_) {
            const auto& c = query_.case_assumptions[idx];
            out.push_back("SGDC set_case_analysis fixes " + c.name + " to " + (c.high ? "1" : "0") + ".");
        }
        for (const auto& name : quasi_static_assumed_)
            out.push_back("SGDC quasi_static " + name + " is assumed not to change during transfers.");
        return out;
    }

    // ── Functions of one clock step ──

    Fn variable(const Variable& v) {
        const auto [it, added] = levels_.try_emplace(v, uint32_t(variables_.size()));
        if (added) {
            if (variables_.size() >= MaxVariables)
                throw GiveUp{TooManyStates, false, 0, "variables", MaxVariables};
            variables_.push_back(v);
        }
        return bdd_->variable(it->second);
    }

    // The value of a leaf for one reader. Sets `own` when no other register may share it.
    Fn leafValue(Bit leaf, View& view, bool& own) {
        const bool after = view.step != 0;
        // The latch of a clock gate samples the payload apart from the flop behind it.
        const auto probe = [&] {
            own = true;
            return variable({Kind::Probe, leaf, isRegister(view.reader) || in_time_ ? 0 : view.reader});
        };
        if (isInput(leaf)) {
            if (const auto it = running_.find(leaf); it != running_.end())
                return Fn(it->second);
            if (query_.schedule) {
                // Clock levels are correlated across samples. The edge
                // schedule constrains ticks only, not duty cycles.
                const auto& pin = g_.leafOf(leaf);
                if (isClock(leaf) || query_.is_clock(*pin.symbol, pin.bit))
                    throw GiveUp{"A clock is sampled as a data or control input."};
            }
            if (selects_.contains(leaf))
                return variable({Kind::State, leaf});
            const Variable v{isClock(leaf) ? Kind::Unknown : Kind::Input, leaf, 0, after};
            if (const auto it = view.input_levels.find(leaf); it != view.input_levels.end()) {
                variables_[it->second] = v;
                levels_.emplace(v, it->second);
                return bdd_->variable(it->second);
            }
            return variable(v);
        }
        if (isRegister(leaf)) {
            if (view.probe && contains(*view.probe, leaf))
                return probe();
            if (after) {
                own = true;
                if (leaf == view.reader && view.self != None)
                    return view.self;
                return isTracked(leaf) ? stateAfter(leaf, view.step)
                                       : variable({Kind::Register, leaf, isSettled(leaf) ? 0 : view.reader, true});
            }
            if (view.before) {
                own = true;
                return currentOf(leaf);
            }
            // The registers of a clock agree on a value only if it is settled and changes with that clock.
            const bool late = canTrack(leaf) && changesLate(leaf) && isTracked(leaf); // any register can show a reset
            own = !canTrack(leaf) || clockOf(leaf) != view.clock || late || !(isTracked(leaf) || isSettled(leaf));
            if (!own || leaf == view.reader || (late && in_time_))
                return currentOf(leaf);
            if (!isTracked(leaf))
                return variable({Kind::Register, leaf, view.reader});
            // Distinct edges in the periodic RTL model see each completed
            // register update. Keep the free-clock model for asynchronous loads.
            if (query_.schedule && !nested_ && !late)
                return currentOf(leaf);
            const Fn fresh = variable({Kind::Fresh, leaf, view.clock});
            const Fn choice = variable({Kind::Choice, leaf, view.reader});
            return bdd_->ite(fresh, choice, currentOf(leaf));
        }
        if (view.probe && mayRead(leaf, *view.probe))
            return probe();
        const auto& from = sourcesOf(leaf);
        effort_.spend(from.registers.size());
        const bool local = !after && !from.unknown && std::ranges::all_of(from.registers, [&](Bit r) {
            return canTrack(r) && clockOf(r) == view.clock && isSettled(r);
        });
        own = !local;
        return variable({Kind::Unknown, leaf, local ? 0 : view.reader, after});
    }

    Fn valueOf(Bit root, View& view) {
        auto& shared = view.step || view.probe || view.apart || view.before ? view.memo : shared_[view.clock];
        auto find = [&](Bit x) -> const Fn* {
            if (const auto it = view.memo.find(x >> 1); it != view.memo.end())
                return &it->second;
            const auto it = shared.find(x >> 1);
            return it == shared.end() ? nullptr : &it->second;
        };
        auto get = [&](Bit x) { return *find(x) ^ (x & 1); };
        // Operands in order, so that the bits of words that are compared or added sit together.
        std::vector<Bit> stack{root};
        while (!stack.empty()) {
            const Bit x = stack.back();
            if (find(x)) {
                stack.pop_back();
                continue;
            }
            const auto n = g_.node(x);
            bool own = false;
            Fn out = False;
            if (const auto it = running_nodes_.find(x >> 1); it != running_nodes_.end()) {
                out = Fn(it->second);
                if (const auto ci = case_node_index_.find(x >> 1); ci != case_node_index_.end())
                    used_case_nodes_.insert(ci->second);
            } else if (BitGraph::isLeaf(n)) {
                out = leafValue(x & ~Bit(1), view, own);
            } else if (n.kind != BitGraph::Kind::Constant) {
                // Resolve the guard in this reader's view before building a
                // wide operand. A constant guard can itself be reader-local.
                if (!find(n.a)) {
                    stack.push_back(n.a);
                    continue;
                }
                const Fn a = get(n.a);
                own = view.memo.contains(n.a >> 1);
                if (n.kind == BitGraph::Kind::And && a == False) {
                    out = False;
                } else if (n.kind == BitGraph::Kind::Mux && (a == False || a == True)) {
                    const Bit selected = a == True ? n.b : n.c;
                    if (!find(selected)) {
                        stack.push_back(selected);
                        continue;
                    }
                    own |= view.memo.contains(selected >> 1);
                    out = get(selected);
                } else {
                    const auto height = stack.size();
                    if (n.kind == BitGraph::Kind::Mux && !find(n.c))
                        stack.push_back(n.c);
                    if (!find(n.b))
                        stack.push_back(n.b);
                    if (stack.size() > height)
                        continue;
                    own |= view.memo.contains(n.b >> 1);
                    if (n.kind == BitGraph::Kind::Mux)
                        own |= view.memo.contains(n.c >> 1);
                    out = n.kind == BitGraph::Kind::And   ? bdd_->both(a, get(n.b))
                          : n.kind == BitGraph::Kind::Xor ? bdd_->differ(a, get(n.b))
                                                          : bdd_->ite(a, get(n.b), get(n.c));
                }
            }
            (own ? view.memo : shared).emplace(x >> 1, out);
            stack.pop_back();
        }
        return get(root);
    }

    Fn currentOf(Bit leaf) { return variable({isTracked(leaf) ? Kind::State : Kind::Register, leaf}); }

    // When a parity reduction precedes a decoder, allocating a whole
    // bus at once can separate the pairs of a comparison. Prefer the
    // order of their uses outside the reduction.
    void orderInputs(Bit root, View& view) {
        if (isInput(root) || !faninOf(root).orderInputs)
            return;
        const auto& shared = shared_[view.clock];
        std::unordered_set<Bit> seen[2];
        std::vector<std::pair<Bit, bool>> todo{{root, false}};
        Word pins;
        size_t budget = std::min(MaxOrderNodes, effort_.left / 8);
        bool moved = false, sawState = false, afterState = false;
        while (!todo.empty()) {
            const auto [bit, parity] = todo.back();
            todo.pop_back();
            const Bit x = bit & ~Bit(1);
            if (!x || shared.contains(x >> 1) || !seen[parity].insert(x).second)
                continue;
            if (!budget)
                return;
            --budget;
            effort_.spend(1);
            const auto& n = g_.node(x);
            if (BitGraph::isLeaf(n)) {
                // A decoder may already interleave inputs with a registered
                // mask, even through enables. Keep those pairs together.
                if (x != view.reader && !seen[!parity].contains(x)) {
                    if (isInput(x))
                        afterState |= sawState;
                    else if (afterState)
                        return;
                    else
                        sawState = true;
                }
                if (!parity && isInput(x) && !isFixed(x) && !isClock(x)) {
                    moved |= seen[true].contains(x);
                    pins.push_back(x);
                }
                continue;
            }
            // Logic inside a reduction like ^(a & b) can also pair words.
            if (parity && n.kind != BitGraph::Kind::Xor)
                return;
            bool reduction = false;
            if (n.kind == BitGraph::Kind::Xor) {
                const auto& a = g_.node(n.a);
                const auto& b = g_.node(n.b);
                const bool left = a.kind == n.kind, right = b.kind == n.kind;
                // A reduction of pairwise XORs, ^(a ^ b), can already
                // interleave two buses before either is decoded.
                auto pair = [&](const auto& x) { return isInput(x.a) && isInput(x.b); };
                if (left && right && (pair(a) || pair(b)))
                    return;
                reduction = left || right;
            }
            for (Bit operand : {n.c, n.b, n.a})
                todo.emplace_back(operand, parity || reduction);
        }
        if (!moved)
            return;
        // valueOf visits every unshared leaf. Reserve only new levels:
        // a preceding register read can still reveal that a pin is a clock.
        for (Bit x : pins) {
            if (levels_.contains({Kind::Input, x}) || levels_.contains({Kind::Unknown, x}))
                continue;
            if (variables_.size() >= MaxVariables)
                throw GiveUp{TooManyStates, false, 0, "variables", MaxVariables};
            view.input_levels.emplace(x, uint32_t(variables_.size()));
            variables_.push_back({Kind::Input, x});
        }
    }

    // What a register loads at an edge of its clock.
    Fn loadOf(Bit leaf) {
        if (const auto it = loads_.find(leaf); it != loads_.end())
            return it->second;
        View view{leaf, clockOf(leaf)};
        const Bit next = model_.ungated(leaf);
        orderInputs(next, view);
        Fn out = valueOf(next, view);
        std::vector<Fn> by;
        // A first stage on an input pin samples it on its own. Inputs that go
        // through logic are taken as synchronous, and agree for all readers.
        if (const auto pin = sampledPin(leaf); pin && !running_.contains(*pin) && !passesLogic(*pin, clockOf(leaf))) {
            Fn own = variable({Kind::Input, *pin, leaf});
            const Fn shared = variable({Kind::Input, *pin});
            if (in_time_ && std::ranges::any_of(tracked_, [&](Bit x) { return drivesControl(*pin, x); }))
                own = bdd_->ite(bdd_->differ(shared, variable({Kind::Input, *pin, 0, true})), own, shared);
            by.resize(variables_.size(), None);
            by[bdd_->level(shared)] = own;
            out = bdd_->compose(out, by);
        }
        out = gated(leaf, out, view, by);
        loaded_.push_back(leaf);
        loads_.emplace(leaf, out);
        return out;
    }
    // What a register holds after a clock edge that would load `out` if its clock gates are open. One latch
    // reads what opens a gate, for all the registers behind it. `own` replaces the values of the pins that this
    // register samples on its own.
    Fn gated(Bit leaf, Fn out, View& view, const std::vector<Fn>& own = {}) {
        const auto& clocking = model_.clocking(leaf);
        if (clocking.latches.empty())
            return out;
        Fn ticks = True;
        for (const auto& [latch, open] : clocking.latches) {
            View by{latch, view.clock};
            by.probe = view.probe;
            ticks = bdd_->both(ticks, valueOf(open, by));
        }
        for (const Bit control : clocking.controls) {
            const Fn active = valueOf(control, view);
            ticks = bdd_->either(ticks, own.empty() ? active : bdd_->compose(active, own));
        }
        return bdd_->ite(ticks, out, currentOf(leaf));
    }
    // The input pin that a register copies. What its resets add is not logic on the way: inputs that
    // stay inactive, registers behind its asynchronous controls, those that only synchronize a reset,
    // and its own value if a reset leaves that alone. Nor is its clock gate, unless the pin opens that
    // as well.
    std::optional<Bit> sampledPin(Bit r) {
        const Bit next = model_.ungated(r);
        std::optional<Bit> pin;
        std::vector<Bit> resets;
        if (isInput(next))
            pin = next & ~Bit(1);
        else
            for (const Bit x : leavesOf(next)) {
                if (isFixed(x) || (isRegister(x) && drivesControl(x, r)))
                    continue;
                if (x == r || (pinsOf(x) && std::ranges::all_of(*pinsOf(x), [&](Bit p) { return isFixed(p); }))) {
                    resets.push_back(x);
                    continue;
                }
                if (pin || !isInput(x))
                    return std::nullopt;
                pin = x;
            }
        if (!pin || contains(leavesOf(model_.clocking(r).gate), *pin))
            return std::nullopt;
        if (!resets.empty()) {
            Held held;
            for (const auto& [x, level] : running_)
                held[x >> 1] = level;
            Settled values;
            settle(resets, held, values);
            values.known.erase(r);
            for (const Bit c : model_.clocking(r).controls)
                if (!BitGraph::isConstant(c))
                    held[c >> 1] = c & 1;
            std::optional<bool> copies[2];
            for (const bool level : {false, true}) {
                held[*pin >> 1] = level;
                copies[level] = constantOf(next, held, values.known);
            }
            if (!copies[0] || !copies[1] || *copies[0] == *copies[1])
                return std::nullopt;
        }
        return pin;
    }
    // Whether logic of a register in view reads a pin at the edges of a clock, as data or to open its clock gate.
    bool passesLogic(Bit pin, Bit clock) {
        if (!logic_pins_) {
            logic_pins_.emplace();
            for (const auto* word : {&tracked_, &payload_, &readers_})
                for (const Bit r : *word)
                    for (const Bit root : {model_.ungated(r), model_.clocking(r).gate})
                        for (const Bit x : leavesOf(root))
                            if (isInput(x) && !drivesControl(x, r) && sampledPin(r) != x)
                                logic_pins_->emplace(x, clockOf(r));
        }
        return logic_pins_->contains({pin, clock});
    }
    // Whether an input keeps one value while the design runs.
    bool isFixed(Bit x) const { return running_.contains(x) || selects_.contains(x); }
    bool drivesControl(Bit x, Bit r) {
        return std::ranges::any_of(model_.clocking(r).controls, [&](Bit c) { return contains(leavesOf(c), x); });
    }

    bool isLive(Bit control) const { return !BitGraph::isConstant(control) && !forced_off_.contains(control); }
    bool hasLiveControl(Bit leaf) {
        return std::ranges::any_of(model_.clocking(leaf).controls, [&](Bit c) { return isLive(c); });
    }

    // The value of a register after a tick of `clock`, with its asynchronous controls.
    Fn stateAfter(Bit leaf, Bit clock) {
        const auto [it, added] = after_.try_emplace({leaf, clock}, None);
        if (!added) {
            if (it->second == None)
                throw GiveUp{"Asynchronous controls depend on each other."};
            return it->second;
        }
        const Fn out = controlled(leaf, stateAt(leaf, clock), clock);
        after_[{leaf, clock}] = out;
        return out;
    }
    // The value of a register at a tick of `clock`: what it loads, or for another clock what the inputs
    // have made of it. They have their values since before the edge, and set or clear a register at once.
    Fn stateAt(Bit leaf, Bit clock) {
        if (clockOf(leaf) == clock)
            return loadOf(leaf);
        return clock != NoClock && changesWithPin(leaf) ? controlled(leaf, currentOf(leaf), 0) : currentOf(leaf);
    }
    // What the asynchronous controls of a register make of a value, before an edge or after the one in `step`.
    Fn controlled(Bit leaf, Fn out, Bit step) {
        for (const Bit control : model_.clocking(leaf).controls) {
            if (forced_off_.contains(control))
                continue;
            // A register with such a control of its own can pulse between two clock edges.
            for (const Bit x : leavesOf(control))
                if (isTracked(x) && hasLiveControl(x))
                    throw GiveUp{"Asynchronous controls depend on each other."};
            View view{leaf, clockOf(leaf), step};
            view.before = step == 0;
            const Fn active = valueOf(control, view);
            if (active == False)
                continue;
            view.self = out;
            // Mostly a constant, and then nothing else that the register reads matters.
            const auto value = constantOf(model_.ungated(leaf), {{control >> 1, !(control & 1)}}, {});
            out = bdd_->ite(active, value ? Fn(*value) : valueOf(model_.ungated(leaf), view), out);
        }
        return out;
    }

    // Whether the branch of an asynchronous control replaces the value of a capturing register.
    Fn overrides(Bit bit, Bit control) {
        if (constantOf(model_.ungated(bit), {{control >> 1, !(control & 1)}}, {}))
            return True;
        Word word = payload_;
        word.push_back(bit);
        View branch{bit, to_, to_};
        branch.probe = &word;
        branch.memo.emplace(control >> 1, Fn(!(control & 1)));
        const Fn out = valueOf(model_.ungated(bit), branch);
        for (const auto level : bdd_->support(out))
            if (const auto v = variables_[level]; v.kind == Kind::Probe && v.leaf != bit)
                throw GiveUp{nameOf(bit) + " loads " + nameOf(payload_[0]) + " without a clock edge."};
        const auto probes = levelsOf([](const Variable& v) { return v.kind == Kind::Probe; });
        return bdd_->both(bdd_->exists(out, probes), bdd_->exists(out ^ 1, probes)) ^ 1;
    }

    // Whether a payload bit changes at a tick of `clock`, and for the receiver after the edge.
    Fn changeAt(Bit clock) {
        std::vector<Fn> changes;
        for (const Bit bit : payload_)
            changes.push_back(
                bdd_->differ(stateAfter(bit, clock), clock == to_ ? stateAt(bit, clock) : currentOf(bit)));
        // The last variables first: the other way, each bit copies the result for the ones before it.
        Fn out = False;
        for (; !changes.empty(); changes.pop_back())
            out = bdd_->either(changes.back(), out);
        return out;
    }

    Fn after(const Variable& v, Bit clock) {
        if (v.kind == Kind::State)
            return isInput(v.leaf) ? variable(v) : stateAfter(v.leaf, clock);
        if (v.kind == Kind::Dirty)
            return clock == to_ ? changeAt(clock) : bdd_->either(variable(v), changeAt(clock));
        // What a register has at the reader's own edge is in time for the next one, unlike what an
        // asynchronous control does to it later.
        const Fn change =
            bdd_->differ(stateAfter(v.leaf, clock), clock == v.by ? stateAt(v.leaf, clock) : currentOf(v.leaf));
        // Only the last change before the reader's own edge can be too close to it.
        const bool restart = clock == v.by || (clock == clockOf(v.leaf) && !changesLate(v.leaf));
        return restart ? change : bdd_->either(variable(v), change);
    }

    // The levels of the variables of some kinds, as a set to quantify.
    template <typename F> std::vector<bool> levelsOf(F&& f) const {
        std::vector<bool> out;
        for (const auto& v : variables_)
            out.push_back(f(v));
        return out;
    }

    // What decides the next value of a register: its data, its controls and what opens its clock gates. The
    // latch of a gate samples on its own, so a read counts even if the gate and the data cancel it out.
    std::vector<Bit> inputsOf(Bit leaf) {
        const auto& clocking = model_.clocking(leaf);
        auto out = clocking.controls;
        out.push_back(model_.ungated(leaf));
        for (const auto& [latch, open] : clocking.latches)
            out.push_back(open);
        return out;
    }

    // Walk shared logic once for a group of destination bits. Propagate the set of readers
    // backwards, stopping at each flop, input or opaque expression. Only the masks survive.
    void foldInputs(const Word& capture) {
        if (inputs_.capture == capture) {
            effort_.spend(inputs_.steps); // the result must not depend on query order
            return;
        }
        // A failed walk must not publish a partial summary.
        std::vector<HoldInputs::Group> groups;
        Word previousRoots;
        std::vector<uint64_t> previousReaders;
        const size_t before = effort_.left;
        for (size_t first = 0; first < capture.size(); first += 64) {
            Word roots;
            std::vector<uint64_t> readers;
            for (size_t i = first; i < std::min(first + 64, capture.size()); ++i)
                for (const Bit x : inputsOf(capture[i])) {
                    roots.push_back(x);
                    readers.push_back(uint64_t(1) << (i - first));
                }
            // Broadcast data can repeat across adjacent 64-bit groups.
            // Never reuse a mask when even one root moves to another lane.
            if (!groups.empty() && previousRoots == roots && previousReaders == readers) {
                effort_.spend(1 + groups.back().leaves.size());
                groups.push_back(groups.back());
                continue;
            }
            const auto& cone = coneOf(roots);
            std::vector<uint64_t> reach(cone.size());
            for (size_t i = 0; i < roots.size(); ++i)
                reach[place_.at(roots[i] >> 1)] |= readers[i];
            auto& group = groups.emplace_back();
            for (size_t i = cone.size(); i-- > 0;) {
                const auto& n = g_.node(cone[i] << 1);
                if (BitGraph::isLeaf(n)) {
                    if (n.kind == BitGraph::Kind::Input)
                        continue; // a primary input cannot be the payload register
                    group.leaves.push_back(cone[i] << 1);
                    group.readers.push_back(reach[i]);
                } else if (n.kind != BitGraph::Kind::Constant) {
                    for (const Bit x : {n.a, n.b, n.c})
                        reach[place_.at(x >> 1)] |= reach[i];
                }
            }
            previousRoots = std::move(roots);
            previousReaders = std::move(readers);
        }
        inputs_.capture = capture;
        inputs_.groups = std::move(groups);
        inputs_.steps = before - effort_.left;
    }

    // Cut one compound control at its output. A separate route into a load
    // value or any clock gate invalidates the cut. A control can still
    // change several registers between edges, so the hold stays open.
    bool asyncControlCut(const Transfer& transfer, Bit control) {
        if (transfer.payload.size() != query_.payload.size() || transfer.capture.size() != query_.capture.size() ||
            BitGraph::isLeaf(g_.node(control)))
            return false;
        const auto& from = sourcesOf(control);
        if (std::ranges::none_of(transfer.payload, [&](Bit x) { return from.registers.contains(x); }))
            return false;
        const auto& c = model_.clocking(transfer.capture.front());
        if (c.problem || c.controls.size() != 1 || c.controls.front() != control || clockMayRead(c.edge, true) ||
            clockMayRead(c.gate, true) ||
            std::ranges::any_of(c.latches, [&](const auto& gate) { return clockMayRead(gate.second, true); }))
            return false;
        const std::unordered_set<Bit> payload(transfer.payload.begin(), transfer.payload.end());
        slang::flat_hash_map<Bit, bool> known;
        known.emplace(control & ~Bit(1), false);
        for (Bit bit : transfer.capture)
            if (model_.clocking(bit).block != c.block || guardReads(model_.ungated(bit), payload, known, true))
                return false;
        return true;
    }

    // The registers of the query, and of the payload the bits that the capture can depend on.
    Transfer connected(bool* controlCut = nullptr) {
        Transfer out;
        std::vector<Bit> opaque;
        std::unordered_set<Bit> read;
        for (const auto* word : {&query_.payload, &query_.capture})
            for (const Bit bit : *word) {
                if (isRegister(bit))
                    (word == &query_.payload ? out.payload : out.capture).push_back(bit);
                else if (word == &query_.capture && isOpaque(bit))
                    throw GiveUp{nameOf(bit) + " is not a register that is modelled: " + g_.leafOf(bit).what + "."};
            }
        for (const Bit bit : out.capture)
            for (const Bit control : model_.clocking(bit).controls)
                for (const Bit x : leavesOf(control))
                    if (mayRead(x, out.payload)) {
                        if (controlCut) {
                            try {
                                *controlCut = asyncControlCut(out, control);
                            } catch (const GiveUp&) {
                                // Preserve the original asynchronous-control diagnostic.
                            }
                        }
                        throw GiveUp{nameOf(x) + " reaches an asynchronous control of " + nameOf(bit) + "."};
                    }
        foldInputs(out.capture);
        for (const auto& group : inputs_.groups)
            for (const Bit x : group.leaves)
                if (isRegister(x))
                    read.insert(x);
                else if (!contains(opaque, x))
                    opaque.push_back(x);
        // Other logic without a model can read a payload bit that has none, too.
        const bool hidden = std::ranges::any_of(opaque, [&](Bit x) {
            return g_.leafOf(x).what != std::string_view(BitModel::Shared) && sourcesOf(x).unknown;
        });
        for (const Bit bit : query_.payload)
            if (isOpaque(bit) && (hidden || contains(opaque, bit)))
                throw GiveUp{nameOf(bit) + " is not a register that is modelled: " + g_.leafOf(bit).what + "."};
        std::erase_if(out.payload, [&](Bit bit) {
            return !read.contains(bit) && std::ranges::none_of(opaque, [&](Bit x) { return mayRead(x, {bit}); });
        });
        return out;
    }

    // For each receiver state, which values and which payload paths are possible?
    // Inputs and foreign flops may arrive independently at every use. Only
    // guards in the receiver can establish that two paths exclude one another.
    bool blocked(const Transfer& transfer, Bdd& bdd, bool localOnly,
                 const std::unordered_map<Bit, bool>* fixed = nullptr) {
        const auto& receiver = model_.clocking(transfer.capture.front());
        Word roots;
        for (const Bit bit : transfer.capture) {
            const auto& clock = model_.clocking(bit);
            if (clock.edge != receiver.edge || clock.controls != receiver.controls)
                return false;
            roots.push_back(model_.ungated(bit));
        }
        // Unrelated opaque expressions can take either value at every use.
        // Resolve their inputs before coneOf, which reuses the same scratch.
        bool opaque = false;
        for (const auto& group : inputs_.groups)
            for (const Bit x : group.leaves)
                if (isOpaque(x)) {
                    if (mayRead(x, transfer.payload))
                        return false;
                    opaque = true;
                }
        const auto& cone = coneOf(roots);
        const std::unordered_set<Bit> payload(transfer.payload.begin(), transfer.payload.end());
        // Look for complementary guards without building the entire unrelated
        // data decode. Dropping a variable only adds possible paths.
        std::vector<uint8_t> polarity;
        if (opaque) {
            polarity.resize(cone.size());
            for (const auto id : cone) {
                const auto& n = g_.node(id << 1);
                if (!BitGraph::isLeaf(n) && n.kind != BitGraph::Kind::Constant)
                    for (const Bit x : {n.a, n.b, n.c})
                        polarity[place_.at(x >> 1)] |= 1u << (x & 1);
            }
        }
        struct Values {
            Fn zero, one, reads;
        };
        std::vector<Values> values(cone.size(), {True, False, False});
        auto get = [&](Bit x) {
            auto v = values[place_.at(x >> 1)];
            if (x & 1)
                std::swap(v.zero, v.one);
            return v;
        };
        for (size_t i = 0; i < cone.size(); ++i) {
            const Bit x = cone[i] << 1;
            const auto n = g_.node(x);
            if (n.kind == BitGraph::Kind::Constant)
                continue;
            if (BitGraph::isLeaf(n)) {
                if (!isRegister(x) && !isInput(x) && !isOpaque(x))
                    return false;
                values[i] = {True, True, payload.contains(x) ? True : False};
                if (fixed) {
                    if (const auto it = fixed->find(x); it != fixed->end() && !values[i].reads)
                        values[i] = it->second ? Values{False, True, False} : Values{True, False, False};
                    // Leave every other occurrence independent, including local FFs.
                    continue;
                }
                if (!values[i].reads && isRegister(x) && (!opaque || polarity[i] == 3) &&
                    (!localOnly || (canTrack(x) && model_.clocking(x).edge == receiver.edge &&
                                    model_.clocking(x).controls == receiver.controls))) {
                    const Fn v = bdd.variable(cone[i]);
                    values[i] = {v ^ 1, v, False};
                }
                continue;
            }
            const auto a = get(n.a), b = get(n.b);
            if (n.kind == BitGraph::Kind::And) {
                values[i] = {bdd.either(a.zero, b.zero), bdd.both(a.one, b.one),
                             bdd.either(bdd.both(a.reads, b.one), bdd.both(b.reads, a.one))};
                continue;
            }
            // XOR selects between the inverted and original second operand.
            const auto yes = n.kind == BitGraph::Kind::Xor ? get(n.b ^ 1) : b;
            const auto no = n.kind == BitGraph::Kind::Xor ? b : get(n.c);
            auto select = [&](Fn t, Fn f) {
                if (a.zero == (a.one ^ 1))
                    return bdd.ite(a.one, t, f);
                return bdd.either(bdd.both(a.one, t), bdd.both(a.zero, f));
            };
            values[i] = {select(yes.zero, no.zero), select(yes.one, no.one),
                         bdd.either(a.reads, select(yes.reads, no.reads))};
        }
        return std::ranges::none_of(roots, [&](Bit root) { return get(root).reads != False; });
    }

    // An over-approximation of the receiver states in which a node can
    // be zero, be one, or carry any copy of the payload. At a join only
    // literals required on every alternative survive. Losing a literal
    // can leave a real exclusion undecided, never create an exclusion.
    struct Guard {
        uint64_t high = 0, low = 0;
        bool impossible() const { return (high & low) != 0; }
        Guard operator&(Guard b) const { return {high | b.high, low | b.low}; }
        Guard operator|(Guard b) const {
            if (impossible())
                return b;
            if (b.impossible())
                return *this;
            return {high & b.high, low & b.low};
        }
    };

    // Keep only the most recent D cone. Local operand indices let the
    // support check for opaque leaves reuse the graph traversal scratch.
    const HoldInputs::GuardCone& guardCone(const Word& roots) {
        if (inputs_.guards.roots == roots) {
            effort_.spend(inputs_.guards.nodes.size());
            return inputs_.guards;
        }
        Word registers;
        const auto& nodes = coneOf(roots, effort_, &registers);
        HoldInputs::GuardCone cone;
        cone.roots = roots;
        cone.nodes.reserve(nodes.size());
        std::vector<uint8_t> polarity(nodes.size());
        const auto local = [&](Bit x) { return (place_.at(x >> 1) << 1) | (x & 1); };
        for (const auto id : nodes) {
            auto n = g_.node(id << 1);
            if (BitGraph::isLeaf(n))
                n.a = id << 1;
            else if (n.kind != BitGraph::Kind::Constant) {
                for (Bit* x : {&n.a, &n.b, &n.c}) {
                    *x = local(*x);
                    polarity[*x >> 1] |= 1u << (*x & 1);
                }
                if (n.kind == BitGraph::Kind::Mux)
                    polarity[n.a >> 1] = 3;
            }
            cone.nodes.push_back(n);
        }
        for (const Bit x : roots)
            cone.outputs.push_back(local(x));
        // Prefer registers near D, in the original breadth-first order.
        for (const auto id : registers) {
            const auto slot = place_.at(id);
            if (polarity[slot] == 3)
                cone.candidates.push_back(slot);
        }
        inputs_.guards = std::move(cone);
        return inputs_.guards;
    }

    // Keep one dependency bit per visited signal for this sender.
    // Only a complete walk can establish independence for every branch.
    // A hit establishes possible dependence for the root alone.
    bool guardReads(Bit root, const std::unordered_set<Bit>& payload, slang::flat_hash_map<Bit, bool>& known,
                    bool followLatches = false) {
        // All bits of a word can share one read list, including nested words.
        const auto representative = [&](Bit x) {
            x &= ~Bit(1);
            // Latches have individual drivers even when their read lists are null.
            if (followLatches)
                return x;
            return isOpaque(x) ? alike_.try_emplace(model_.reads(x), x).first->second & ~Bit(1) : x;
        };
        root = representative(root);
        if (const auto it = known.find(root); it != known.end())
            return it->second;
        Word todo;
        const auto add = [&](Bit x) {
            x = representative(x);
            // A back edge can reuse the provisional false inside this
            // walk. Stop testing as soon as any branch reaches a source.
            if (const auto [it, added] = known.try_emplace(x, false); !added)
                return it->second;
            effort_.spend(1);
            todo.push_back(x);
            return false;
        };
        add(root);
        size_t i = 0;
        for (; i < todo.size(); ++i) {
            const Bit x = todo[i];
            const auto n = g_.node(x);
            if (n.kind == BitGraph::Kind::Register) {
                if (payload.contains(x))
                    break;
            } else if (n.kind == BitGraph::Kind::Opaque) {
                const auto* reads = model_.reads(x);
                const auto latch = !reads && followLatches ? model_.latchSources(x) : std::nullopt;
                if (latch)
                    reads = &*latch;
                if (!reads)
                    break;
                effort_.spend(reads->size());
                if (std::ranges::any_of(*reads, add))
                    break;
            } else if (n.kind == BitGraph::Kind::Pending)
                break;
            else if (!BitGraph::isLeaf(n) && n.kind != BitGraph::Kind::Constant && (add(n.a) || add(n.b) || add(n.c)))
                break;
        }
        if (i == todo.size())
            return false;
        for (const Bit x : todo)
            known.erase(x);
        known.emplace(root, true);
        return true;
    }

    bool wideMasked(bool& truncated) {
        if (query_.capture.empty() || query_.payload.empty() ||
            !std::ranges::all_of(query_.payload, [&](Bit x) { return isRegister(x); }))
            return false;
        Word roots;
        for (const Bit x : query_.capture) {
            if (!isRegister(x) || !canTrack(x) ||
                model_.clocking(x).block != model_.clocking(query_.capture.front()).block)
                return false;
            roots.push_back(model_.ungated(x));
        }
        const auto clock = model_.clocking(query_.capture.front());
        if (controlMayRead(query_.capture.front()))
            return false;

        const auto& cone = guardCone(roots);
        const auto& nodes = cone.nodes;
        slang::flat_hash_map<Bit, bool> known;
        const std::unordered_set<Bit> payload(query_.payload.begin(), query_.payload.end());
        struct Values {
            Guard zero, one, reads;
        };
        const Guard any{}, never{1, 1};
        std::vector<Values> values(nodes.size(), {any, any, never});
        const auto isLocalGuard = [&](uint32_t slot) {
            if (nodes[slot].kind != BitGraph::Kind::Register)
                return false;
            const Bit x = nodes[slot].a;
            if (payload.contains(x) || !canTrack(x))
                return false;
            const auto& c = model_.clocking(x);
            // An unreset receiver can rely on this guard only when every
            // asynchronous control is inactive in the elaborated model.
            return c.edge == clock.edge && c.gate == clock.gate &&
                   (c.controls == clock.controls ||
                    std::ranges::all_of(c.controls, [](Bit b) { return b == BitGraph::False; }));
        };
        // A wide feedback word can fill the exact guard slots before
        // the first independent selector. Preserve BFS order in each group.
        constexpr uint32_t MaxExactGuards = 24;
        std::span<const uint32_t> candidates = cone.candidates;
        Word ordered;
        if (query_.capture.size() >= MaxExactGuards && candidates.size() > MaxExactGuards) {
            const std::unordered_set<Bit> feedback(query_.capture.begin(), query_.capture.end());
            ordered = cone.candidates;
            std::stable_partition(ordered.begin(), ordered.end(),
                                  [&](uint32_t slot) { return !feedback.contains(nodes[slot].a); });
            candidates = ordered;
        }
        uint64_t mask = 1;
        for (const auto slot : candidates) {
            if (!isLocalGuard(slot))
                continue;
            values[slot] = {{0, mask}, {mask, 0}, never};
            mask <<= 1;
            if (!mask)
                break;
        }
        const auto get = [&](Bit x) {
            auto v = values[x >> 1];
            if (x & 1)
                std::swap(v.zero, v.one);
            return v;
        };
        for (size_t i = 0; i < nodes.size(); ++i) {
            const auto& n = nodes[i];
            if (n.kind == BitGraph::Kind::Constant)
                values[i] = {any, never, never};
            else if (BitGraph::isLeaf(n)) {
                if (n.kind == BitGraph::Kind::Pending)
                    return false;
                if (payload.contains(n.a) || (n.kind == BitGraph::Kind::Opaque && guardReads(n.a, payload, known)))
                    values[i].reads = any;
            } else {
                const auto a = get(n.a), b = get(n.b);
                if (n.kind == BitGraph::Kind::And) {
                    values[i] = {a.zero | b.zero, a.one & b.one, (a.reads & b.one) | (a.one & b.reads)};
                    continue;
                }
                const auto yes = n.kind == BitGraph::Kind::Xor ? get(n.b ^ 1) : b;
                const auto no = n.kind == BitGraph::Kind::Xor ? b : get(n.c);
                const auto select = [&](Guard t, Guard f) { return (a.one & t) | (a.zero & f); };
                const Guard diff = (yes.one & no.zero) | (yes.zero & no.one);
                values[i] = {select(yes.zero, no.zero), select(yes.one, no.one),
                             (a.reads & diff) | select(yes.reads, no.reads)};
            }
        }
        if (std::ranges::all_of(cone.outputs, [&](Bit x) { return get(x).reads.impossible(); }))
            return true;

        // Partition active nodes into payload-tainted (bit 0) and masking sibling (bit 1)
        // sub-cones so bounded BDD passes focus on guards shared between them.
        // When the entire cone cannot fit twice, spend the remaining work on
        // possible reads and a short guard prefix. Unexpanded inputs stay unknown.
        // Keep a short prefix in cones that cannot afford even half a second walk.
        const uint8_t guardPrefix = effort_.left < nodes.size() / 2 ? 4 : 8;
        const bool compact = nodes.size() > effort_.left;
        truncated = compact && query_.capture.size() >= 32 && nodes.size() >= MaxGuardSteps / 2;
        std::vector<uint8_t> depth(compact ? nodes.size() : 0);
        std::vector<uint8_t> role(nodes.size(), 0);
        for (const Bit outBit : cone.outputs)
            if (!values[outBit >> 1].reads.impossible())
                role[outBit >> 1] |= 1;
        for (size_t i = nodes.size(); i-- > 0;) {
            const uint8_t r = role[i];
            if (!r)
                continue;
            effort_.spend(1);
            if (compact && (r & 1))
                depth[i] = guardPrefix;
            const auto& n = nodes[i];
            if (n.kind == BitGraph::Kind::Constant || BitGraph::isLeaf(n))
                continue;
            const auto prop = [&](Bit op, uint8_t bits) {
                if (compact) {
                    if (!depth[i])
                        return;
                    depth[op >> 1] = std::max(depth[op >> 1], uint8_t(depth[i] - 1));
                }
                role[op >> 1] |= bits;
            };
            if (r & 2) {
                prop(n.a, 2);
                prop(n.b, 2);
                if (n.kind == BitGraph::Kind::Mux)
                    prop(n.c, 2);
            }
            if (r & 1) {
                const bool ra = !values[n.a >> 1].reads.impossible();
                const bool rb = !values[n.b >> 1].reads.impossible();
                const bool rc = n.kind == BitGraph::Kind::Mux && !values[n.c >> 1].reads.impossible();
                if (n.kind == BitGraph::Kind::And) {
                    prop(n.a, ra ? 1 : 2);
                    prop(n.b, rb ? 1 : 2);
                    if (ra && rb) {
                        prop(n.a, 2);
                        prop(n.b, 2);
                    }
                } else if (n.kind == BitGraph::Kind::Xor) {
                    prop(n.a, ra ? 1 : 2);
                    prop(n.b, rb ? 1 : 2);
                } else {
                    prop(n.a, ra ? 1 : 2);
                    prop(n.b, rb ? 1 : 2);
                    prop(n.c, rc ? 1 : 2);
                }
            }
        }

        // Equal wire IDs at two mux inputs imply one sampled value only
        // for logic made entirely of settled receiver state and constants.
        std::vector<uint8_t> localOnly(nodes.size(), 0);
        for (size_t i = 0; i < nodes.size(); ++i) {
            const auto& n = nodes[i];
            if (n.kind == BitGraph::Kind::Constant)
                localOnly[i] = 1;
            else if (BitGraph::isLeaf(n))
                localOnly[i] = isLocalGuard(uint32_t(i)) ? 1 : 0;
            else
                localOnly[i] = localOnly[n.a >> 1] && localOnly[n.b >> 1] &&
                               (n.kind != BitGraph::Kind::Mux || localOnly[n.c >> 1]);
        }

        // Evaluate 3-valued exact taint over a chosen set of local-only cut nodes.
        // Every node in `vars` must depend solely on Constants and local guard FFs.
        struct Exact {
            Fn zero, one, reads;
        };
        const auto runExactBdd = [&](const std::vector<uint32_t>& vars, bool checkMuxChain) {
            if (vars.empty())
                return false;
            try {
                Bdd bdd(effort_, std::min(query_.bdd_nodes, MaxMaskNodes));
                std::vector<Exact> exact(nodes.size(), {True, True, False});
                std::vector<uint8_t> isVar(nodes.size(), 0);
                for (uint32_t idx = 0; idx < vars.size(); ++idx) {
                    const uint32_t slot = vars[idx];
                    const Fn v = bdd.variable(idx);
                    exact[slot] = {v ^ 1, v, False};
                    isVar[slot] = 1;
                }
                const auto term = [&](Bit x) {
                    auto f = exact[x >> 1];
                    if (x & 1)
                        std::swap(f.zero, f.one);
                    return f;
                };
                for (size_t i = 0; i < nodes.size(); ++i) {
                    if (isVar[i])
                        continue;
                    if (!role[i]) {
                        exact[i].reads = values[i].reads.impossible() ? False : True;
                        continue;
                    }
                    const auto& n = nodes[i];
                    if (n.kind == BitGraph::Kind::Constant) {
                        exact[i] = {True, False, False};
                    } else if (BitGraph::isLeaf(n)) {
                        exact[i].reads = values[i].reads.impossible() ? False : True;
                    } else {
                        const auto a = term(n.a), b = term(n.b);
                        if (n.kind == BitGraph::Kind::And) {
                            exact[i] = {bdd.either(a.zero, b.zero), bdd.both(a.one, b.one),
                                        bdd.either(bdd.both(a.reads, b.one), bdd.both(b.reads, a.one))};
                            continue;
                        }
                        const auto yes = n.kind == BitGraph::Kind::Xor ? term(n.b ^ 1) : b;
                        const auto no = n.kind == BitGraph::Kind::Xor ? b : term(n.c);
                        const auto select = [&](Fn t, Fn f) {
                            if (a.zero == (a.one ^ 1))
                                return bdd.ite(a.one, t, f);
                            return bdd.either(bdd.both(a.one, t), bdd.both(a.zero, f));
                        };
                        Fn diff = bdd.either(bdd.both(yes.one, no.zero), bdd.both(yes.zero, no.one));
                        if (checkMuxChain && n.kind == BitGraph::Kind::Mux && a.reads != False && diff != False) {
                            // Refine nested Mux(a, x, Mux(g, y, x)) where wire identity shows both
                            // arms agree whenever g is false, without allocating extra BDD variables.
                            auto differsFrom = [&](auto&& self, Bit u, Bit target, int depth) -> Fn {
                                if (u == target && localOnly[u >> 1])
                                    return False;
                                if (u == (target ^ 1))
                                    return True;
                                const auto& nu = nodes[u >> 1];
                                if (depth > 0 && nu.kind == BitGraph::Kind::Mux) {
                                    const auto su = term(nu.a);
                                    const Bit flip = u & 1;
                                    const Fn dt = self(self, nu.b ^ flip, target, depth - 1);
                                    const Fn df = self(self, nu.c ^ flip, target, depth - 1);
                                    const Fn sel = su.zero == (su.one ^ 1)
                                                       ? bdd.ite(su.one, dt, df)
                                                       : bdd.either(bdd.both(su.one, dt), bdd.both(su.zero, df));
                                    return bdd.either(su.reads, sel);
                                }
                                const auto tu = term(u), tt = term(target);
                                return bdd.either(bdd.both(tu.one, tt.zero), bdd.both(tu.zero, tt.one));
                            };
                            diff = bdd.both(diff, differsFrom(differsFrom, n.c, n.b, 8));
                            if (diff != False)
                                diff = bdd.both(diff, differsFrom(differsFrom, n.b, n.c, 8));
                        }
                        exact[i] = {select(yes.zero, no.zero), select(yes.one, no.one),
                                    bdd.either(bdd.both(a.reads, diff), select(yes.reads, no.reads))};
                    }
                }
                return std::ranges::all_of(cone.outputs,
                                           [&](Bit x) { return !role[x >> 1] || term(x).reads == False; });
            } catch (const GiveUp& e) {
                if (e.requested != 0)
                    throw;
                return false;
            }
        };

        // Pass 2: Local receiver guard registers, prioritizing those shared between
        // tainted and masking-sibling sub-cones before falling back to BFS order.
        {
            std::vector<uint32_t> vars;
            std::unordered_set<uint32_t> picked;
            const auto pick = [&](uint32_t slot) {
                if (vars.size() < MaxExactGuards && picked.insert(slot).second)
                    vars.push_back(slot);
            };
            for (const auto slot : candidates)
                if (values[slot].one.high && role[slot] == 3)
                    pick(slot);
            if (vars.size() < MaxExactGuards)
                for (size_t i = 0; i < nodes.size(); ++i)
                    if (role[i] == 3 && isLocalGuard(uint32_t(i)))
                        pick(uint32_t(i));
            if (vars.size() < MaxExactGuards)
                for (const auto slot : candidates)
                    if (values[slot].one.high && role[slot] != 0)
                        pick(slot);
            if (runExactBdd(vars, true))
                return true;
        }

        // Pass 3: Local-only cut-point abstraction guided by conflicting blocker polarity.
        // Any node whose entire leaf cone consists of Constants and local guard FFs takes
        // one settled Boolean value at this edge; abstracting minimal conflicting cut-points
        // (e.g. a shared muxed op_type decode) is a sound over-approximation.
        {
            // bit 0: required 1 (uninverted); bit 1: required 0 (inverted).
            std::vector<uint8_t> bpol(nodes.size(), 0);
            const auto flipPol = [](uint8_t p) { return uint8_t(((p & 1) << 1) | ((p & 2) >> 1)); };
            const auto want = [&](Bit x, uint8_t p) { bpol[x >> 1] |= (x & 1) ? flipPol(p) : p; };
            for (size_t i = nodes.size(); i-- > 0;) {
                if (!(role[i] & 1))
                    continue;
                const auto& n = nodes[i];
                if (n.kind == BitGraph::Kind::Constant || BitGraph::isLeaf(n))
                    continue;
                const bool ra = !values[n.a >> 1].reads.impossible();
                const bool rb = !values[n.b >> 1].reads.impossible();
                if (n.kind == BitGraph::Kind::And) {
                    if (!ra && rb)
                        want(n.a, 1);
                    if (!rb && ra)
                        want(n.b, 1);
                } else if (n.kind == BitGraph::Kind::Mux) {
                    const bool rc = !values[n.c >> 1].reads.impossible();
                    if (!ra) {
                        if (rb && !rc)
                            want(n.a, 1);
                        else if (!rb && rc)
                            want(n.a, 2);
                    } else if (!rb && !rc) {
                        if (nodes[n.b >> 1].kind == BitGraph::Kind::Constant)
                            want(n.c, (n.b & 1) ? 2 : 1);
                        else if (nodes[n.c >> 1].kind == BitGraph::Kind::Constant)
                            want(n.b, (n.c & 1) ? 2 : 1);
                    }
                }
            }
            for (size_t i = nodes.size(); i-- > 0;) {
                const uint8_t p = bpol[i];
                if (!p || !role[i])
                    continue;
                const auto& n = nodes[i];
                if (n.kind == BitGraph::Kind::And) {
                    want(n.a, p);
                    want(n.b, p);
                } else if (n.kind == BitGraph::Kind::Mux) {
                    if (nodes[n.b >> 1].kind == BitGraph::Kind::Constant) {
                        want(n.a, (n.b & 1) ? p : flipPol(p));
                        want(n.c, p);
                    } else if (nodes[n.c >> 1].kind == BitGraph::Kind::Constant) {
                        want(n.a, (n.c & 1) ? flipPol(p) : p);
                        want(n.b, p);
                    }
                }
            }
            std::vector<uint32_t> cutVars;
            std::vector<uint8_t> det(nodes.size(), 0);
            for (size_t i = 0; i < nodes.size(); ++i) {
                const auto& n = nodes[i];
                if (n.kind == BitGraph::Kind::Constant) {
                    det[i] = 1;
                    continue;
                }
                if (!localOnly[i])
                    continue;
                if (!BitGraph::isLeaf(n))
                    det[i] = det[n.a >> 1] && det[n.b >> 1] && (n.kind != BitGraph::Kind::Mux || det[n.c >> 1]);
                if (!det[i] && bpol[i] == 3) {
                    cutVars.push_back(uint32_t(i));
                    det[i] = 1;
                }
            }
            // Prefer shared local decodes to unrelated control bits when the cut overflows.
            if (cutVars.size() > MaxExactGuards) {
                // A compact prefix can end at an opcode's input bits. Dropping
                // those leaves also loses the relation between sibling decodes.
                if (compact && guardPrefix > 4 &&
                    runExactBdd({cutVars.begin(), cutVars.begin() + MaxExactGuards}, false))
                    return true;
                std::stable_partition(cutVars.begin(), cutVars.end(),
                                      [&](uint32_t i) { return !BitGraph::isLeaf(nodes[i]); });
                cutVars.resize(MaxExactGuards);
            }
            // A mux selector can settle a reconvergent read even if it only
            // appears as a selector and carries no explicit blocker polarity.
            for (const auto slot : candidates) {
                if (cutVars.size() >= MaxExactGuards)
                    break;
                if (localOnly[slot] && values[slot].one.high && role[slot] && !det[slot]) {
                    cutVars.push_back(slot);
                    det[slot] = 1;
                }
            }
            if (runExactBdd(cutVars, false))
                return true;
        }

        // A coherent 0/1 substitution misses reconverging paths that can
        // sample different values of the same asynchronous select.
        return false;
    }

    bool masked(const Transfer& transfer) {
        // The union of the cones fits in the sum charged for the reader masks.
        const size_t budget = std::min(MaxMaskNodes, effort_.left / 8);
        if (inputs_.steps > budget)
            return false;
        Effort work{budget, false};
        bool result = false;
        try {
            Bdd bdd(work, std::min(query_.bdd_nodes, MaxMaskNodes));
            // Expanding clocks and resets can be expensive. Only do so when
            // there is a candidate, then repeat without assuming foreign state.
            result = blocked(transfer, bdd, false) && blocked(transfer, bdd, true);
        } catch (const GiveUp&) {
            // Continue the temporal search with the remaining budget.
        }
        effort_.spend(budget - work.left);
        return result;
    }

    // Leaves of `root` that can still affect its value while `active` holds.
    void asyncLoadLeaves(Bit root, Bit active, Word& out) {
        constexpr uint32_t Unknown = UnknownLevel, Pending = 3;
        Held forced;
        Word expand{active};
        while (!expand.empty()) {
            const Bit b = expand.back();
            expand.pop_back();
            const bool val = !(b & 1);
            if (!forced.try_emplace(b >> 1, val).second)
                continue;
            if (val && g_.node(b).kind == BitGraph::Kind::And) {
                expand.push_back(g_.node(b).a);
                expand.push_back(g_.node(b).b);
            }
        }
        place_.clear();
        cone_.clear();
        auto forcedVal = [&](Bit x) -> uint32_t {
            if (const auto it = forced.find(x >> 1); it != forced.end())
                return it->second ^ (x & 1);
            return Unknown;
        };
        auto get = [&](Bit x) {
            if (const auto v = forcedVal(x); v != Unknown)
                return v;
            const auto it = place_.find(x >> 1);
            if (it == place_.end()) {
                effort_.spend(1);
                cone_.push_back(x >> 1);
                return Pending;
            }
            return it->second == Unknown ? Unknown : it->second ^ (x & 1);
        };
        auto evaluate = [&](uint32_t index) -> uint32_t {
            if (const auto it = forced.find(index); it != forced.end())
                return it->second;
            const auto& n = g_.node(index << 1);
            if (n.kind == BitGraph::Kind::Constant)
                return 0;
            if (BitGraph::isLeaf(n))
                return Unknown;
            if (n.kind == BitGraph::Kind::And && (forcedVal(n.a) == 0 || forcedVal(n.b) == 0))
                return 0;
            const auto a = get(n.a);
            if (a == Pending)
                return Pending;
            if (n.kind == BitGraph::Kind::And && !a)
                return 0;
            if (n.kind == BitGraph::Kind::Xor && a == Unknown)
                return Unknown;
            if (n.kind == BitGraph::Kind::Mux && a != Unknown)
                return get(a ? n.b : n.c);
            const auto b = get(n.b);
            if (b == Pending)
                return Pending;
            if (n.kind == BitGraph::Kind::And)
                return b == 0 ? 0 : std::max(a, b);
            if (n.kind == BitGraph::Kind::Xor)
                return b == Unknown ? Unknown : a ^ b;
            if (b == Unknown)
                return Unknown;
            const auto c = get(n.c);
            return c == Pending || b == c ? c : Unknown;
        };
        if (get(root) == Pending) {
            while (!cone_.empty()) {
                const auto index = cone_.back();
                const auto value = evaluate(index);
                if (value != Pending) {
                    place_.emplace(index, value);
                    cone_.pop_back();
                }
            }
        }
        auto valOf = [&](Bit x) -> uint32_t {
            if (const auto v = forcedVal(x); v != Unknown)
                return v;
            const auto& n = g_.node(x);
            if (n.kind == BitGraph::Kind::Constant)
                return x & 1;
            const auto it = place_.find(x >> 1);
            if (it == place_.end() || it->second == Unknown)
                return Unknown;
            return it->second ^ (x & 1);
        };
        if (valOf(root) != Unknown)
            return;
        std::unordered_set<uint32_t> visited;
        Word stack{root};
        while (!stack.empty()) {
            const Bit bit = stack.back();
            stack.pop_back();
            if (valOf(bit) != Unknown || !visited.insert(bit >> 1).second)
                continue;
            const auto& n = g_.node(bit);
            if (BitGraph::isLeaf(n)) {
                out.push_back(bit & ~Bit(1));
                continue;
            }
            if (n.kind == BitGraph::Kind::And || n.kind == BitGraph::Kind::Xor) {
                stack.push_back(n.a);
                stack.push_back(n.b);
            } else {
                const auto s = valOf(n.a);
                if (s == 1)
                    stack.push_back(n.b);
                else if (s == 0)
                    stack.push_back(n.c);
                else {
                    stack.push_back(n.a);
                    stack.push_back(n.b);
                    stack.push_back(n.c);
                }
            }
        }
    }

    // Whether `query_.payload` can move `root` asynchronously, directly or
    // through latches and intermediate registers' clocks, asynchronous
    // controls, or asynchronous load values. Synchronous D inputs are skipped.
    bool clockMayRead(Bit root, bool fixedState = false) {
        const std::unordered_set<Bit> payload(query_.payload.begin(), query_.payload.end());
        std::unordered_set<Bit> seen;
        Word todo{root};
        while (!todo.empty()) {
            const Bit signal = todo.back();
            todo.pop_back();
            const Word leaves = leavesOf(signal);
            for (const Bit x : leaves) {
                if (payload.contains(x))
                    return true;
                if (isInput(x))
                    continue;
                if (g_.node(x).kind == BitGraph::Kind::Pending)
                    return true;
                if (!seen.insert(x).second)
                    continue;
                if (isRegister(x)) {
                    // Only the one-edge cut holds pre-edge FF outputs fixed.
                    // Transparent latches still expose their data and enable.
                    if (fixedState)
                        continue;
                    if (!canTrack(x))
                        return true;
                    const auto& c = model_.clocking(x);
                    todo.push_back(c.edge);
                    todo.push_back(c.gate);
                    todo.push_back(c.runs);
                    for (const auto& gate : c.latches)
                        todo.push_back(gate.second);
                    for (const Bit ctrl : c.controls) {
                        todo.push_back(ctrl);
                        asyncLoadLeaves(model_.ungated(x), ctrl, todo);
                    }
                    continue;
                }
                if (const auto inputs = model_.latchSources(x)) {
                    effort_.spend(inputs->size());
                    todo.insert(todo.end(), inputs->begin(), inputs->end());
                } else if (const auto* reads = model_.reads(x)) {
                    effort_.spend(reads->size());
                    todo.insert(todo.end(), reads->begin(), reads->end());
                } else {
                    return true;
                }
            }
        }
        return false;
    }

    bool controlMayRead(Bit x) {
        if (!canTrack(x))
            return true;
        const auto& clock = model_.clocking(x);
        if (clockMayRead(clock.edge) || clockMayRead(clock.gate) || clockMayRead(clock.runs))
            return true;
        if (std::ranges::any_of(clock.controls, [&](Bit c) { return clockMayRead(c); }))
            return true;
        return std::ranges::any_of(clock.latches, [&](const auto& gate) { return clockMayRead(gate.second); });
    }

    // Every possible reader must be a copy. Opaque dependencies can
    // conceal an enabled reader, so leave those for the full search.
    bool directCopy(const Transfer& transfer) {
        if (transfer.payload.empty() || transfer.payload.size() != query_.payload.size())
            return false;
        for (const auto& group : inputs_.groups)
            if (std::ranges::any_of(group.leaves, [&](Bit x) { return !isRegister(x); }))
                return false;
        capture_ = transfer.capture;
        const auto readers = readersOf(transfer.payload);
        const std::unordered_set<Bit> sources(transfer.payload.begin(), transfer.payload.end());
        return !readers.empty() && std::ranges::all_of(readers, [&](Bit bit) {
            if (!canTrack(bit))
                return false;
            const auto& clock = model_.clocking(bit);
            const Bit data = model_.ungated(bit);
            if (sources.contains(data))
                return true;
            const auto& node = g_.node(data);
            if (clock.controls.size() != 1 || node.kind != BitGraph::Kind::And)
                return false;
            const Bit normal = clock.controls.front() ^ 1;
            // Reset to one is ~(normal & ~source). With reset inactive
            // the data operand must still have the original source polarity.
            const Bit inversion = data & 1;
            return (node.a == normal && sources.contains(node.b ^ inversion)) ||
                   (node.b == normal && sources.contains(node.a ^ inversion));
        });
    }

    bool isUnread(const Transfer& transfer) {
        return !transfer.capture.empty() && (transfer.payload.empty() || masked(transfer)) &&
               std::ranges::none_of(transfer.capture, [&](Bit x) { return controlMayRead(x); });
    }

    void begin(const Transfer& transfer) {
        payload_ = word_ = transfer.payload;
        capture_ = transfer.capture;
        if (word_.empty() || capture_.empty())
            throw GiveUp{"No path from the payload to the capturing register is modelled."};
        for (const auto* word : {&word_, &capture_})
            for (const Bit bit : *word) {
                if (const auto* problem = problemOf(bit))
                    throw GiveUp{nameOf(bit) + " has " + problem + "."};
                if (clockOf(bit) != clockOf((*word)[0]))
                    throw GiveUp{nameOf(bit) + " has bits on several clocks."};
            }
        from_ = clockOf(word_[0]);
        to_ = clockOf(capture_[0]);
        if (from_ == to_)
            throw GiveUp{"Both registers use the same clock."};
    }

    // Build the capture predicate before expanding the logic at the sender.
    void build() {
        phase_ = "reset";
        converged_.clear();
        readResets();
        if (follow_reset_ && !held_in_reset_.empty()) {
            Held forced = held_in_reset_;
            for (const auto& [bit, value] : starts_.known)
                if (isReset(bit))
                    forced[bit >> 1] = value;
            // Keep timed facts out of settle(). Otherwise a downstream
            // register can inherit its predecessor's bound one edge early.
            for (const Bit bit : tracked_)
                if (isRegister(bit) && !starts_.known.contains(bit))
                    if (const auto value = afterResetEdges(bit, forced))
                        converged_.emplace(bit, *value);
        }
        phase_ = "capture";
        bdd_.emplace(effort_, payload_.size() > 1 ? std::min(query_.bdd_nodes, MaxWordNodes) : query_.bdd_nodes);
        delay_domain_ = True;
        variables_.clear();
        levels_.clear();
        shared_.clear();
        loads_.clear();
        loaded_.clear();
        logic_pins_.reset();
        after_.clear();
        clocks_ = {from_, to_};
        // A register on an edge of the reset itself keeps its value after the start.
        for (const Bit bit : {payload_[0], capture_[0]})
            if (isFixed(clockOf(bit) & ~Bit(1)))
                throw GiveUp{nameOf(bit) + " only changes at an edge of " + nameOf(clockOf(bit)) +
                             ", which keeps its level after the start." + inactivePins("search")};
        for (const Bit bit : tracked_)
            if (!contains(clocks_, clockOf(bit)) && !isFixed(clockOf(bit) & ~Bit(1)))
                clocks_.push_back(clockOf(bit));
        // The steps have inputs at an edge and after it. Before the first one an input can act as well.
        if (std::ranges::any_of(tracked_, [&](Bit bit) { return changesWithPin(bit); }))
            clocks_.push_back(NoClock);

        // The capturing register depends on the payload at this edge.
        captures_.clear();
        hidden_ = 0;
        may_capture_ = must_capture_ = False;
        for (const Bit bit : readers_) {
            View view{bit, to_};
            view.probe = &payload_;
            const Fn f = gated(bit, valueOf(model_.ungated(bit), view), view);
            const auto probes = levelsOf([](const Variable& v) { return v.kind == Kind::Probe; });
            Fn depends = bdd_->both(bdd_->exists(f, probes), bdd_->exists(f ^ 1, probes));
            // An asynchronous control that is active after the edge overrides what the register captures.
            View over{bit, to_, to_};
            for (const Bit control : model_.clocking(bit).controls)
                if (isLive(control))
                    depends = bdd_->both(depends, bdd_->both(valueOf(control, over), overrides(bit, control)) ^ 1);
            if (depends == False)
                continue;
            captured_ = bit;
            may_capture_ = bdd_->either(may_capture_, depends);
            const auto support = bdd_->support(f);
            const auto hidden = std::ranges::find_if(support, [&](uint32_t level) {
                return variables_[level].kind == Kind::Probe && !isRegister(variables_[level].leaf);
            });
            if (hidden != support.end())
                hidden_ = variables_[*hidden].leaf;
            captures_.push_back({bit, f, hidden == support.end() ? depends : False});
            must_capture_ = bdd_->either(must_capture_, captures_.back().when);
        }
    }

    // A phase is a residue x in [0, S+D), where S and D count edges.
    // Source edges advance x by D, destination edges reduce x by S.
    // An invalid move sets all bits, outside the valid range forever.
    void restrictPeriods(const HoldSchedule& schedule) {
        if (clocks_.size() != 2 || from_ == to_)
            throw GiveUp{"The data-hold cone has steps beyond two primary clocks."};
        const auto n = schedule.size();
        const auto first = variables_.size();
        std::vector<Fn> phase;
        for (unsigned j = 0; j < std::bit_width(n); ++j)
            phase.push_back(variable({Kind::Phase, 0, j}));
        std::tie(source_turn_, dest_turn_) = scheduleSteps(*bdd_, schedule, phase, steps_[0], steps_[1]);
        for (size_t i = first; i < variables_.size(); ++i) {
            steps_[0][i] = bdd_->either(steps_[0][i], source_turn_ ^ 1);
            steps_[1][i] = bdd_->either(steps_[1][i], dest_turn_ ^ 1);
        }
        may_capture_ = bdd_->both(may_capture_, dest_turn_);
        must_capture_ = bdd_->both(must_capture_, dest_turn_);
    }

    void buildSteps() {
        phase_ = "transition";
        steps_.assign(clocks_.size(), {});
        const Fn dirty = variable({Kind::Dirty});
        // Reading a state variable can add others, up to the end of the list.
        for (uint32_t level = 0; level < variables_.size(); ++level)
            for (size_t c = 0; c < clocks_.size(); ++c) {
                const auto v = variables_[level];
                steps_[c].push_back(isState(v) ? after(v, clocks_[c]) : None);
            }
        source_turn_ = dest_turn_ = True;
        if (query_.schedule && !nested_)
            restrictPeriods(*query_.schedule);
        may_ = bdd_->both(dirty, may_capture_);
        must_ = bdd_->both(dirty, must_capture_);
    }

    // The controls that only read pins that keep their level, so that they set or clear a register from the
    // start on, with the constant that it gets.
    std::vector<std::pair<Bit, bool>> fixedControls(Bit leaf) {
        std::vector<std::pair<Bit, bool>> out;
        for (const Bit control : model_.clocking(leaf).controls)
            if (isLive(control) && std::ranges::all_of(leavesOf(control), [&](Bit x) { return isFixed(x); }))
                if (const auto held = constantOf(model_.ungated(leaf), {{control >> 1, !(control & 1)}}, {}))
                    out.emplace_back(control, *held);
        return out;
    }

    bool payloadSettled() {
        auto starts = starts_;
        return std::ranges::all_of(payload_, [&](Bit bit) {
            if (held_in_reset_.empty())
                return startOf(bit) || constantOf(model_.ungated(bit), {}, {});
            settle({bit}, held_in_reset_, starts);
            return starts.known.contains(bit);
        });
    }

    // The states at the start. Registers that nothing defines are free, or 0 when `zero`.
    Fn start(bool zero) {
        std::vector<Fn> terms;
        for (uint32_t level = 0; level < variables_.size(); ++level) {
            const auto v = variables_[level];
            if (!isState(v) || v.kind == Kind::Phase || isInput(v.leaf))
                continue;
            std::optional<bool> value;
            if (v.kind == Kind::State)
                value = startOf(v.leaf);
            else if (v.kind == Kind::Dirty || startOf(v.leaf).has_value())
                value = false;
            if (!value && zero)
                value = v.kind == Kind::State && atPowerUp(v.leaf, true).value_or(false);
            const Fn own = bdd_->variable(level);
            Fn begin = value ? Fn(*value) : own;
            if (v.kind == Kind::State && !startOf(v.leaf))
                for (const auto& [control, held] : fixedControls(v.leaf)) {
                    View view{v.leaf, clockOf(v.leaf)};
                    begin = bdd_->ite(valueOf(control, view), Fn(held), begin);
                }
            terms.push_back(bdd_->differ(own, begin) ^ 1);
        }
        // Build from the last level to share suffixes. Appending a known
        // reset bit at the bottom would copy the entire prefix for each FF.
        Fn out = True;
        for (auto it = terms.rbegin(); it != terms.rend(); ++it)
            out = bdd_->both(out, *it);
        return out;
    }

    // ── Reachability ──

    // Without the values that can follow the inputs: `f` holds for some of them, or for all (`must`).
    Fn withoutLate(Fn f, bool must) {
        const auto late = levelsOf(isLate);
        return must ? bdd_->forall(f, late) : bdd_->exists(f, late);
    }
    // Then without the inputs, and without the registers that are not tracked.
    Fn project(Fn f, bool must) {
        const auto registers = levelsOf([](const Variable& v) { return v.kind == Kind::Register; });
        const Fn given = bdd_->exists(f, levelsOf(isFree));
        return must ? bdd_->forall(given, registers) : bdd_->exists(given, registers);
    }

    // By level, the variables that no step function of a level above it reads. With
    // `must` only the hidden ones, as those follow the inputs.
    std::vector<std::vector<bool>> droppable(const std::vector<Fn>& step, bool must) const {
        std::vector<std::vector<bool>> out(step.size());
        std::vector<bool> seen(variables_.size());
        for (uint32_t level = 0; level < step.size(); ++level)
            if (step[level] != None)
                for (const auto x : bdd_->support(step[level]))
                    if (!seen[x] && (must ? isLate(variables_[x]) : !isState(variables_[x]))) {
                        seen[x] = true;
                        out[level].resize(variables_.size());
                        out[level][x] = true;
                    }
        return out;
    }

    // Keep the predecessor sets for replay, dropping intermediate nodes
    // from each batch of compositions without moving earlier roots.
    struct RingStorage {
        size_t checkpoint, first;

        void trim(Bdd& bdd, std::vector<Fn>& rings) {
            if (bdd.size() > checkpoint + MaxGarbage) {
                bdd.rewind(checkpoint, std::span(rings).subspan(first));
                checkpoint = bdd.size();
                first = rings.size();
            }
        }
    };

    // Collects in `rings` the states that reach `target` in at most 0, 1, 2, ...
    // clock edges, until one of them is a start state. With `must` they do so
    // whatever the hidden parts of the design hold.
    bool reach(Fn target, Fn from, bool must, std::vector<Fn>& rings, size_t witnessLimit = 0) {
        rings = {bdd_->both(delay_domain_, project(withoutLate(target, must), must))};
        peak_rings_ = std::max(peak_rings_, rings.size());
        std::vector<std::vector<std::vector<bool>>> gone;
        for (const auto& step : steps_)
            gone.push_back(droppable(step, must));
        RingStorage storage{bdd_->size(), rings.size()};
        while (bdd_->both(rings.back(), from) == False) {
            // A local must-path search can stop at the candidate witness.
            // A configured bound cannot turn an incomplete search into a proof.
            if (rings.size() >= query_.max_depth)
                throw GiveUp{"A transfer takes too many clock edges to search.", false, 0, "depth", query_.max_depth};
            if (witnessLimit && rings.size() >= witnessLimit)
                return false;
            Fn next = False;
            for (size_t c = 0; c < steps_.size(); ++c)
                next = bdd_->either(next, withoutLate(bdd_->before(rings.back(), steps_[c], gone[c], must), must));
            next = bdd_->either(rings.back(), bdd_->both(delay_domain_, project(next, must)));
            if (next == rings.back())
                return false;
            rings.push_back(next);
            peak_rings_ = std::max(peak_rings_, rings.size());
            storage.trim(*bdd_, rings);
        }
        return true;
    }

    // Whether no function reads a hidden value, so that what may happen does.
    bool isExact() const {
        const auto hides = [&](Fn f) {
            return f != None && std::ranges::any_of(bdd_->support(f), [&](uint32_t level) {
                       return !isState(variables_[level]) && !isFree(variables_[level]);
                   });
        };
        return may_ == must_ && !hides(may_) &&
               std::ranges::none_of(steps_, [&](const auto& step) { return std::ranges::any_of(step, hides); });
    }

    // What selects between the value that a register has and a new one, or its clock gate, or 0.
    uint32_t loadSelectOf(Bit bit) {
        std::vector<Bit> nodes{model_.ungated(bit)};
        for (size_t i = 0; i < nodes.size() && nodes.size() < 64; ++i) {
            const auto& n = g_.node(nodes[i]);
            if (n.kind == BitGraph::Kind::Constant || BitGraph::isLeaf(n))
                continue;
            if (n.b >> 1 == bit >> 1 || n.c >> 1 == bit >> 1)
                return n.a >> 1;
            if (n.a >> 1 == bit >> 1)
                return n.b >> 1;
            nodes.insert(nodes.end(), {n.a, n.b, n.c});
        }
        return model_.clocking(bit).gate >> 1;
    }

    // Splitting lanes can change reset inference when a lane brings in
    // another register. It can also change how a shared pin is sampled.
    bool sameStartupControls(const Word& known) {
        if (logic_pins_)
            return false;
        std::unordered_set<Bit> shared(known.begin(), known.end());
        for (const auto* word : {&word_, &capture_}) {
            const auto* block = model_.clocking(word->front()).block;
            for (const Bit bit : *word) {
                if (model_.clocking(bit).block != block)
                    return false;
                shared.insert(bit);
            }
        }
        return std::ranges::all_of(view_, [&](Bit x) { return shared.contains(x); }) &&
               std::ranges::none_of(variables_, [&](const Variable& v) {
                   return v.kind == Kind::Unknown || (v.kind == Kind::Register && !shared.contains(v.leaf));
               });
    }

    struct EarlyUse : GiveUp {};
    struct Fanout {
        Bit source, stage;
        std::array<Bit, 2> samplers;
        bool operator==(const Fanout&) const = default;
    };
    struct LaneFanout {
        Word bits;
        Fanout branch;
        std::string reason;
    };

    // Whether the payload is held for a transfer. One bit that can change
    // settles it, and one bit of the capture is enough to show it. After the
    // first bit, the ones that are loaded together, such as an entry of a FIFO,
    // are proven at once, or else in the largest parts that work.
    Outcome decide(const Transfer& transfer) {
        phase_ = "connectivity";
        begin(transfer);
        std::vector<Word> parts;
        std::map<uint32_t, size_t> groups;
        for (const Bit bit : transfer.payload) {
            const auto select = parts.empty() ? None : loadSelectOf(bit);
            const auto [it, added] = groups.try_emplace(select, parts.size());
            if (added)
                parts.emplace_back();
            parts[it->second].push_back(bit);
        }
        std::ranges::reverse(parts);

        bool used = false, start = false;
        std::string direct;
        // Early use blocks a proof for this lane. Another lane can
        // still fail under ordinary digital sampling.
        struct Blocked {
            GiveUp error;
            std::optional<Fanout> branch;
            decltype(running_) running;
            Held reset;
            decltype(selects_) selects;
            decltype(same_clock_) clocks;
            size_t clock_users;
        };
        std::optional<Blocked> blocked;
        size_t most = transfer.payload.size(); // bits to try at once
        std::optional<Word> known;             // the registers that decide the first bit mostly decide the others
        const Word first{transfer.payload[0]};
        readers_ = readersOf(first);
        if (readers_.size() > 1) {
            readers_.resize(1);
            try {
                if (solve(first, used, direct) == Outcome::Changes)
                    return Outcome::Changes;
                known = tracked_;
            } catch (const GiveUp& e) {
                if (e.final)
                    throw;
                trackOnly({});
            }
        }
        while (!parts.empty()) {
            const Word part = std::move(parts.back());
            parts.pop_back();
            if (known)
                trackOnly(*known);
            auto outcome = Outcome::Changes;
            try {
                if (part.size() <= most) {
                    readers_ = readersOf(part);
                    outcome = solve(part, used, direct);
                }
            } catch (const EarlyUse& e) {
                // The group already excluded ordinary captures. Split it
                // further if isolating a lane can change reset inference
                // or the sampling of a shared input.
                const bool independent = running_.empty() && selects_.empty() && !logic_pins_;
                if (nested_ && part.size() == 1)
                    throw;
                if (!nested_ && (part.size() == 1 || independent || (known && sameStartupControls(*known)))) {
                    if (!blocked) {
                        early_reset_ = !held_in_reset_.empty();
                        if (parts.empty())
                            throw;
                        blocked.emplace(e, fanout_, running_, held_in_reset_, selects_, same_clock_,
                                        clock_users_.size());
                    } else if (blocked->branch && fanout_ && blocked->branch != fanout_ &&
                               blocked->running == running_ && blocked->reset == held_in_reset_ &&
                               blocked->selects == selects_ && blocked->clocks == same_clock_)
                        // A packed word can contain independent handshakes.
                        // Only reuse the first context when its assumptions match.
                        lane_fanouts_.push_back({part, *fanout_, e.reason});
                    if (!known)
                        known = tracked_;
                    continue;
                }
                most = part.size() / 2 + 1;
            } catch (const GiveUp& e) {
                // A later unresolved bit cannot clear the first diagnostic.
                // Budget stops still need their own report.
                if (blocked && !e.requested && (e.final || part.size() == 1))
                    break;
                if (e.final || part.size() == 1)
                    throw;
                most = part.size() / 2 + 1;
            }
            if (!known)
                known = tracked_;
            used |= outcome == Outcome::Held;
            if (outcome == Outcome::Held || outcome == Outcome::Unused)
                continue;
            // One lane already needs a startup check. If even the union of
            // changes and captures cannot fail from the ordinary start, no
            // subset can. Keep every lane for individual startup replay.
            if (start && outcome == Outcome::StartDependent && part.size() > 1 && !nested_ &&
                sameStartupControls(*known)) {
                dependent_bits_.insert(dependent_bits_.end(), part.begin(), part.end());
                continue;
            }
            if (part.size() > 1) {
                const auto half = part.begin() + ptrdiff_t(part.size() / 2);
                parts.emplace_back(half, part.end());
                parts.emplace_back(part.begin(), half);
            } else if (outcome == Outcome::Changes) {
                return outcome;
            } else {
                start = true;
                if (!nested_)
                    dependent_bits_.push_back(part.front());
            }
        }
        if (blocked) {
            // Replay the original branch under its own clock and reset assumptions.
            no_condition_ = false;
            fanout_ = blocked->branch;
            running_ = std::move(blocked->running);
            held_in_reset_ = std::move(blocked->reset);
            selects_ = std::move(blocked->selects);
            same_clock_ = std::move(blocked->clocks);
            clock_users_.resize(blocked->clock_users);
            throw std::move(blocked->error);
        }
        if (!direct.empty()) {
            // A proof about the conditional readers cannot clear a
            // separate unconditional data path.
            no_condition_ = true;
            throw GiveUp{std::move(direct), true};
        }
        return start ? Outcome::StartDependent : used ? Outcome::Held : Outcome::Unused;
    }

    // Both follow-up checks rebuild the entire two-clock cone for one
    // lane. The main search may use abstract samples or a change before
    // the first edge. Neither is replayable.
    struct Startup {
        static constexpr size_t FanoutMonitors = 5; // valid, previous data, launch, pending, used
        Search& search;
        const Fanout* split_pair;
        Bdd bdd;
        size_t peak_rings = 0;
        Word regs, pins;
        std::map<Bit, uint32_t> levels;
        std::array<Bit, 2> clocks;
        std::vector<std::vector<Fn>> steps{2}; // A, B, then optional B with one sampler delayed
        Fn observable = False;
        std::vector<Fn> power, asserted, reset;
        std::vector<bool> inputs;
        Fn bad = False;

        Startup(Search& s, Bit tx, Bit rx, const Fanout* pair)
            : search(s), split_pair(pair), bdd(s.effort_, std::min(s.query_.bdd_nodes, MaxWordNodes)), regs{tx, rx},
              levels{{tx, 0}, {rx, 1}}, clocks{s.from_, s.to_} {}

        bool collect() {
            auto& s = search;
            const size_t monitorBits = split_pair ? FanoutMonitors : 2;
            if (s.timedClocks(regs[0], regs[1]))
                return false;
            for (size_t i = 0; i < regs.size(); ++i) {
                const Bit ff = regs[i];
                const auto& c = s.model_.clocking(ff);
                if (s.problemOf(ff) || c.gate != True || c.runs != True || (c.edge != clocks[0] && c.edge != clocks[1]))
                    return false;
                for (const Bit control : c.controls) {
                    const Bit pin = control & ~Bit(1);
                    if (!s.isInput(pin) || !s.running_.contains(pin) || s.running_.at(pin) != (control & 1))
                        return false;
                }
                const auto& leaves = s.leavesOf(s.model_.next(ff));
                s.effort_.spend(1 + leaves.size());
                for (const Bit x : leaves) {
                    if (levels.contains(x) || s.running_.contains(x))
                        continue;
                    if (levels.size() + monitorBits >= MaxVariables)
                        return false;
                    if (s.isRegister(x)) {
                        if (regs.size() >= MaxTracked)
                            return false;
                        levels[x] = uint32_t(regs.size());
                        regs.push_back(x);
                    } else if (s.isInput(x)) {
                        const auto& pin = s.g_.leafOf(x);
                        if (s.isClock(x) || s.isNamed(x) || s.isTest(x) || s.query_.is_clock(*pin.symbol, pin.bit))
                            return false;
                        levels[x] = None;
                        pins.push_back(x);
                    } else
                        return false;
                }
            }
            const auto states = regs.size() + monitorBits;
            inputs.resize(states + pins.size(), false);
            for (size_t i = 0; i < pins.size(); ++i) {
                levels[pins[i]] = uint32_t(states + i);
                inputs[states + i] = true;
            }
            return true;
        }

        bool build() {
            auto& s = search;
            for (uint32_t i = 0; i < regs.size(); ++i) {
                const Bit ff = regs[i], next = s.model_.next(ff);
                const auto init = s.model_.initial(ff);
                if (!init && !s.model_.freeAtPowerUp(ff))
                    return false;
                // A fanout experiment isolates a single split from power-up uncertainty.
                power.push_back(init ? Fn(*init) : split_pair ? False : bdd.variable(i));
                const auto load = [&](bool boot) {
                    return s.functionOf(bdd, next, [&](Bit x) -> Fn {
                        if (const auto it = s.running_.find(x); it != s.running_.end())
                            return boot ? s.held_in_reset_.at(x >> 1) : it->second;
                        return boot && s.isInput(x) ? False : bdd.variable(levels.at(x));
                    });
                };
                const Fn run = load(false);
                const auto& c = s.model_.clocking(ff);
                for (size_t j = 0; j < clocks.size(); ++j)
                    steps[j].push_back(c.edge == clocks[j] ? run : bdd.variable(i));
                reset.push_back(s.held_in_reset_.empty() ? False : load(true));
                const bool async = !s.held_in_reset_.empty() && s.isActive(ff, s.held_in_reset_, {});
                // A register omitted from the asynchronous branch holds its
                // pre-reset value, including a declared initializer.
                if (async && reset.back() > True && reset.back() != bdd.variable(i))
                    return false;
                asserted.push_back(async && reset.back() <= True ? reset.back() : power.back());
            }
            // The two extra state bits record a real receiving edge and the
            // payload observed there. A capture must actually copy this bit.
            const Fn tx = bdd.variable(0), rx = bdd.variable(1);
            const Fn valid = bdd.variable(uint32_t(regs.size())), prev = bdd.variable(uint32_t(regs.size() + 1));
            steps[0].insert(steps[0].end(), {valid, prev});
            steps[1].insert(steps[1].end(), {True, tx});
            const Fn copy = bdd.both(bdd.compose(steps[1][1], {False}) ^ 1, bdd.compose(steps[1][1], {True}));
            // A direct reader can share the word with the guarded transfer.
            // Its normal updates are not evidence of a failed hold.
            if (s.early_reset_ && !split_pair && copy == True)
                return false;
            observable = bdd.both(bdd.both(valid, bdd.differ(prev, tx)), bdd.both(copy, bdd.differ(rx, tx)));
            bad = observable;
            return bad != False && (!split_pair || addFanout(*split_pair));
        }

        bool addFanout(const Fanout& branch) {
            const auto reg = [&](Bit x) { return levels.contains(x) && levels.at(x) < regs.size(); };
            if (!reg(branch.source) || !reg(branch.stage) || !std::ranges::all_of(branch.samplers, reg))
                return false;
            const auto source = levels.at(branch.source), stage = levels.at(branch.stage);
            const Fn request = bdd.variable(source), sample = bdd.variable(stage);
            const Fn incoming = steps[1][stage];
            if (incoming >> 1 != request >> 1 || steps[1][source] != request || steps[0][stage] != sample)
                return false;
            for (const Bit reader : branch.samplers)
                if (steps[1][levels.at(reader)] >> 1 != sample >> 1)
                    return false;

            // A changed request must reach the first stage on the very
            // next edge. Only the following B may split, and another
            // change of request before then cancels the opportunity.
            const auto base = uint32_t(steps[0].size());
            const Fn launched = bdd.variable(base), pending = bdd.variable(base + 1), used = bdd.variable(base + 2);
            const Fn changed = bdd.differ(request, steps[0][source]);
            const Fn launch = bdd.both(changed, bdd.differ(incoming, sample) ^ 1);
            steps[0].insert(steps[0].end(), {launch, bdd.both(pending, changed ^ 1), used});
            steps[1].insert(steps[1].end(), {False, launched, used});
            const Fn split = bdd.both(pending, used ^ 1);
            for (const Bit reader : branch.samplers) {
                auto next = steps[1];
                auto& stored = next[levels.at(reader)];
                stored = bdd.differ(stored, split);
                next.back() = bdd.either(used, split);
                steps.push_back(std::move(next));
            }
            bad = bdd.both(observable, used);
            return true;
        }

        struct Release {
            std::vector<Fn> state;
            size_t pairs, first;
        };
        Release release(size_t pairs, size_t first, std::vector<Release>* shorter = nullptr) {
            Release out{asserted, pairs, first};
            out.state.resize(steps.front().size(), False);
            for (size_t pair = 1; pair <= pairs; ++pair) {
                bool changed = false;
                for (const auto edge : {clocks[first], clocks[1 - first]}) {
                    search.effort_.spend(regs.size());
                    auto next = out.state;
                    for (size_t i = 0; i < regs.size(); ++i)
                        if (search.model_.clocking(regs[i]).edge == edge) {
                            next[i] = bdd.compose(reset[i], out.state);
                            changed |= next[i] != out.state[i];
                        }
                    out.state.swap(next);
                }
                // Both clocks ran with fixed pins. An unchanged pair
                // leaves every longer repetition in this same state.
                if (!changed)
                    break;
                if (shorter && pair < pairs)
                    shorter->push_back({out.state, pair, first});
            }
            return out;
        }

        std::vector<Fn> evaluate(const std::vector<Fn>& functions, const std::vector<Fn>& values) {
            search.effort_.spend(functions.size());
            std::vector<Fn> out;
            for (const Fn f : functions)
                out.push_back(bdd.compose(f, values));
            return out;
        }

        // Each control uses the same pins and clocks as the sensitivity
        // trace. A changed capture in either one cannot isolate the split.
        bool controlsHold(std::array<std::vector<Fn>, 2>& controls, std::vector<Fn>& values, size_t clock, bool split) {
            for (auto& control : controls) {
                std::ranges::copy(control, values.begin());
                if (clock == 1 && bdd.compose(observable, values) != False)
                    return false;
                control = evaluate(steps[clock], values);
            }
            // Each reader may invert its input. Complement its normal
            // update to sample the previous stage value in control one.
            if (split)
                for (const Bit reader : split_pair->samplers)
                    controls[1][levels.at(reader)] ^= 1;
            return true;
        }

        struct Action {
            size_t edge;
            std::vector<std::pair<uint32_t, bool>> pins;
        };

        // After a rejected trace, follow only reachable triples. A backward
        // product would also explore unrelated power-up states in the two
        // controls. Keep concrete FF bits and quantify shared pins per edge.
        bool retry(HoldCheck& out, const Release& boot) {
            using State = std::bitset<3 * (MaxTracked + FanoutMonitors)>;
            struct Node {
                const State* state;
                size_t parent, depth;
                Action action;
            };
            const size_t width = boot.state.size();
            State initial;
            for (size_t i = 0; i < 3 * width; ++i)
                initial[i] = boot.state[i % width];
            std::unordered_set<State> seen{initial}; // pointers to elements survive rehash
            std::vector<Node> queue{{&*seen.begin(), 0, 0, {}}};
            size_t stored = 1;
            bool truncated = false;
            const auto checkpoint = bdd.size();
            std::array<std::vector<Fn>, 3> copies; // split, both new, both old
            for (auto& state : copies)
                state.resize(width);
            for (size_t n = 0; n < queue.size(); ++n) {
                const auto depth = queue[n].depth + 1;
                peak_rings = depth;
                for (size_t c = 0; c < copies.size(); ++c)
                    for (size_t i = 0; i < width; ++i)
                        copies[c][i] = (*queue[n].state)[c * width + i];
                const Fn clean =
                    bdd.both(bdd.compose(observable, copies[1]) ^ 1, bdd.compose(observable, copies[2]) ^ 1);
                if (const Fn hit = bdd.both(clean, bdd.compose(bad, copies[0])); hit != False) {
                    std::vector<Action> path{{1, bdd.shortest(hit)}};
                    for (size_t at = n; at; at = queue[at].parent)
                        path.push_back(std::move(queue[at].action));
                    bdd.rewind(checkpoint, {});
                    return replay(out, boot, True, {}, path);
                }
                if (depth >= search.query_.max_depth) {
                    truncated = true;
                    continue;
                }
                const bool pending = copies[0][width - 2] && !copies[0].back();
                for (size_t edge = 0; edge < (pending ? steps.size() : 2); ++edge) {
                    Fn remaining = edge ? clean : True;
                    if (remaining == False)
                        continue;
                    const auto& normal = steps[edge ? 1 : 0];
                    std::array next{evaluate(steps[edge], copies[0]), evaluate(normal, copies[1]),
                                    evaluate(normal, copies[2])};
                    if (edge >= 2)
                        for (const Bit reader : split_pair->samplers)
                            next[2][levels.at(reader)] ^= 1;
                    // One assignment represents all inputs yielding the same
                    // successor triple. Only the experiment tracks the split.
                    while (remaining != False) {
                        search.effort_.spend(3 * width);
                        Fn choice = remaining;
                        State successor;
                        for (size_t c = 0; c < copies.size(); ++c)
                            for (size_t i = 0; i < (c ? width - 3 : width); ++i) {
                                const Fn zero = bdd.both(choice, next[c][i] ^ 1);
                                if (zero == False)
                                    successor.set(c * width + i);
                                else
                                    choice = zero;
                            }
                        const auto [it, added] = seen.insert(successor);
                        if (added) {
                            auto assignment = bdd.shortest(choice);
                            stored += 1 + assignment.size();
                            if (stored > MaxRetryItems)
                                throw GiveUp{TooManyStates};
                            queue.push_back({&*it, n, depth, {edge, std::move(assignment)}});
                        }
                        remaining = bdd.both(remaining, choice ^ 1);
                    }
                }
                if (bdd.size() > checkpoint + MaxGarbage)
                    bdd.rewind(checkpoint, {});
            }
            if (truncated)
                throw GiveUp{TooManyStates, false, 0, "depth", search.query_.max_depth};
            return false;
        }

        bool replay(HoldCheck& out, const Release& boot, Fn possible, const std::vector<Fn>& rings,
                    const std::vector<Action>& path = {}) {
            auto& s = search;
            auto evidence = std::make_shared<HoldCheck::InitialStateReachability>();
            std::vector<Fn> values(regs.size(), False);
            for (const auto& [i, bit] : bdd.shortest(possible))
                values[i] = bit;
            auto state = evaluate(boot.state, values);
            const auto initial = evaluate(power, values);
            const auto assign = [&](Bit x, Fn v) { return s.bitName(x) + "=" + std::to_string(v); };
            for (size_t i = 0; i < regs.size(); ++i) {
                evidence->power_up.push_back(assign(regs[i], initial[i]));
                evidence->release_state.push_back(assign(regs[i], state[i]));
            }
            for (size_t tick = 0; tick < 2 * boot.pairs; ++tick)
                evidence->reset_edges.push_back(s.clockName(clocks[(boot.first + tick) % 2]));
            HoldCheck check;
            std::shared_ptr<HoldCheck::FanoutCheck> fan;
            std::array<std::vector<Fn>, 2> controls;
            if (split_pair) {
                fan = std::make_shared<HoldCheck::FanoutCheck>();
                controls.fill(state);
            }
            for (const auto& [pin, level] : s.running_) {
                if (boot.pairs)
                    evidence->reset_inputs.push_back(assign(pin, s.held_in_reset_.at(pin >> 1)));
                check.assumptions.push_back(assign(pin, level) + " during operation.");
            }
            check.assumptions.push_back("Independent clock edges. Other inputs are zero unless listed on an edge.");
            const auto checkpoint = bdd.size();
            for (size_t k = path.empty() ? rings.size() : path.size(); k-- > 0;) {
                // Choose one predecessor transition and apply all updates
                // simultaneously. The last step must be the bad capture.
                size_t j = 0;
                Fn options = False;
                if (!path.empty()) {
                    j = path[k].edge;
                    options = True;
                } else if (k) {
                    for (; j < steps.size(); ++j) {
                        options = bdd.compose(bdd.compose(rings[k - 1], steps[j]), state);
                        if (options != False)
                            break;
                    }
                } else {
                    j = 1;
                    options = bdd.compose(bad, state);
                }
                if (options == False)
                    return false;
                values = state;
                values.resize(inputs.size(), False);
                std::string pinsOn;
                for (const auto& [i, bit] : path.empty() ? bdd.shortest(options) : path[k].pins) {
                    values[i] = bit;
                    if (bit)
                        pinsOn += (pinsOn.empty() ? "" : ", ") + assign(pins[i - state.size()], True);
                }
                if (!path.empty() && !k && bdd.compose(bad, values) != True)
                    return false;
                auto next = evaluate(steps[j], values);
                const size_t clock = j == 0 ? 0 : 1;
                if (fan) {
                    const auto& branch = *split_pair;
                    if (j >= 2) {
                        if (fan->split_edge || !next.back())
                            return false;
                        fan->split_edge = check.trace.size() + 1;
                        fan->source = s.bitName(branch.source);
                        fan->stage = s.bitName(branch.stage);
                        fan->delayed_sampler = s.bitName(branch.samplers[j - 2]);
                        fan->other_sampler = s.bitName(branch.samplers[3 - j]);
                        fan->old_value = !state[levels.at(branch.stage)];
                        fan->delayed_value = next[levels.at(branch.samplers[j - 2])];
                        fan->other_value = next[levels.at(branch.samplers[3 - j])];
                    }
                    if (!controlsHold(controls, values, clock, j >= 2))
                        return false;
                }
                const auto change = [&](size_t i) {
                    return s.bitName(regs[i]) + " " + std::to_string(state[i]) + "->" + std::to_string(next[i]);
                };
                check.trace.push_back(s.clockName(clocks[clock]) + " edge: inputs " +
                                      (pinsOn.empty() ? "none" : pinsOn) + "; " + change(0) + ", " + change(1) +
                                      (k ? "" : " (capture)"));
                state.swap(next);
                // Replay carries only concrete bits across edges.
                if (bdd.size() > checkpoint + MaxGarbage)
                    bdd.rewind(checkpoint, {});
            }
            if (fan) {
                if (!fan->split_edge)
                    return false;
                fan->startup = std::move(*evidence);
                fan->assumptions = std::move(check.assumptions);
                fan->assumptions.push_back(
                    "One sampler takes the previous value for one edge after a request transition.");
                fan->trace = std::move(check.trace);
                out.fanout_check = std::move(fan);
                return true;
            }
            check.status = HoldCheck::Status::Conditional;
            check.reason = "With the reported startup conditions, " + s.bitName(regs[0]) + " changes after the last " +
                           s.clockName(clocks[1]) + " edge before " + s.bitName(regs[1]) + " captures it.";
            if (s.early_reset_)
                check.reason += " This trace uses ordinary digital sampling. " + out.reason;
            check.initial_state_reachability = std::move(evidence);
            out = std::move(check);
            return true;
        }

        // Local BDD ids alone cannot identify a lane across two searches.
        // Compare their complete definitions, transition vectors (two for
        // ordinary sampling, four for a split), bad capture and release states.
        struct Lane {
            std::vector<std::array<Fn, 3>> nodes;
            std::vector<std::vector<Fn>> transitions, starts;
            Fn target;
            bool operator==(const Lane&) const = default;
        };

        struct Rejected {
            Bit tx, rx;
            size_t pairs, first;
            const LaneFanout* lane;
        };

        bool find(HoldCheck& out, std::optional<Lane>& unreachable, std::vector<Rejected>& rejected,
                  const LaneFanout* alternate) {
            if (!collect() || !build())
                return false;
            std::vector<Release> boots;
            if (search.held_in_reset_.empty())
                boots.push_back(release(0, 0));
            else {
                const auto keep = [&](Release boot) {
                    if (std::ranges::find(boots, boot.state, &Release::state) == boots.end())
                        boots.push_back(std::move(boot));
                };
                // Preserve the preferred eight-pair trace and reuse the
                // intermediate states computed on the way to it.
                std::vector<Release> shorter;
                for (size_t first = 0; first < 2; ++first)
                    keep(release(8, first, &shorter));
                std::ranges::stable_sort(shorter, {}, &Release::pairs);
                for (auto& boot : shorter)
                    keep(std::move(boot));
            }
            // Early use blocked the proof after checking a settled reset.
            // Only a different release can add startup evidence here.
            if (search.early_reset_ && !split_pair && boots.size() == 1)
                return false;
            std::optional<Lane> lane;
            if ((split_pair || search.early_reset_) && search.word_.size() > 1 && bdd.size() <= MaxGarbage) {
                search.effort_.spend(bdd.size());
                lane.emplace();
                lane->target = bad;
                lane->transitions = steps;
                for (const auto& boot : boots)
                    lane->starts.push_back(boot.state);
                lane->nodes.reserve(bdd.size() - 1);
                for (Fn f = 2; f < 2 * bdd.size(); f += 2)
                    lane->nodes.push_back({bdd.level(f), bdd.low(f), bdd.high(f)});
                if (lane == unreachable)
                    return false;
            }
            // Grow the set of states that can reach a bad capture in k
            // edges. Only a hit composed with an actual release is evidence.
            std::vector<Fn> rings{bdd.exists(bad, inputs)};
            RingStorage storage{bdd.size(), rings.size()};
            while (true) {
                peak_rings = rings.size();
                const Fn here = rings.back();
                for (auto boot = boots.begin(); boot != boots.end();) {
                    if (const Fn possible = bdd.compose(here, boot->state); possible != False) {
                        if (replay(out, *boot, possible, rings))
                            return true;
                        // This release failed a control. A different reset
                        // order or duration may still isolate the split.
                        lane.reset();
                        if (split_pair)
                            rejected.push_back({regs[0], regs[1], boot->pairs, boot->first, alternate});
                        boot = boots.erase(boot);
                    } else
                        ++boot;
                }
                if (boots.empty())
                    break;
                // A truncated search cannot establish an unreachable lane.
                if (rings.size() >= search.query_.max_depth)
                    throw GiveUp{TooManyStates, false, 0, "depth", search.query_.max_depth};
                Fn more = here;
                for (const auto& step : steps)
                    more = bdd.either(more, bdd.exists(bdd.compose(here, step), inputs));
                if (more == here) {
                    // Only a fixed point with no reachable candidate can
                    // be reused, never a timeout or a rejected replay.
                    if (lane)
                        unreachable = std::move(lane);
                    break;
                }
                rings.push_back(more);
                storage.trim(bdd, rings);
            }
            return false;
        }
    };

    bool canReplayStartup() const {
        return isInput(from_) && isInput(to_) && (from_ >> 1) != (to_ >> 1) && selects_.empty() &&
               !running_.contains(from_ & ~Bit(1)) && !running_.contains(to_ & ~Bit(1));
    }

    void reviewWitnesses(HoldCheck& check) {
        bdd_.reset();
        std::optional<Startup> probe;
        std::optional<Startup::Lane> unreachable;
        std::vector<Startup::Rejected> rejected;
        const Fanout* first = nullptr;
        bool limited = false;
        std::shared_ptr<const HoldCheck::ResourceLimit> stop;
        const auto tryLane = [&](Bit tx, Bit rx, const LaneFanout* lane, const Startup::Rejected* again = nullptr) {
            effort_.spend(1);
            probe.emplace(*this, tx, rx, lane ? &lane->branch : first);
            try {
                const bool found = again ? probe->collect() && probe->build() &&
                                               probe->retry(check, probe->release(again->pairs, again->first))
                                         : probe->find(check, unreachable, rejected, lane);
                if (found && lane)
                    check.reason = lane->reason;
                return found;
            } catch (const GiveUp& e) {
                // A local state limit leaves other lanes available.
                if (e.requested || e.reason != TooManyStates)
                    throw;
                limited = true;
                if (e.resource)
                    stop = std::make_shared<HoldCheck::ResourceLimit>(
                        e.resource, (lane || first) ? "fanout_sensitivity" : "initial_state_reachability", e.limit,
                        query_.effort, spent(), probe->regs.size(), probe->peak_rings);
                return false;
            }
        };
        const auto scan = [&](const Word& bits, const LaneFanout* lane) {
            for (const Bit tx : bits) {
                effort_.spend(capture_.size());
                for (const Bit rx : readersOf({tx}))
                    if (tryLane(tx, rx, lane))
                        return true;
            }
            return false;
        };
        try {
            // Look for an ordinary startup failure across the whole word
            // before introducing a hypothetical split on any lane.
            if (early_reset_ && scan(word_, nullptr))
                return;
            if (start_dependent_ && scan(dependent_bits_, nullptr))
                return;
            if (fanout_) {
                first = &*fanout_;
                if (scan(word_, nullptr))
                    return;
            }
            for (const auto& lane : lane_fanouts_)
                if (scan(lane.bits, &lane))
                    return;
            // A hard retry must not spend the budget of a later lane's first replay.
            for (const auto& item : rejected)
                if (tryLane(item.tx, item.rx, item.lane, &item))
                    return;
            if (limited) {
                if (!check.resource_limit)
                    check.resource_limit = std::move(stop);
                throw GiveUp{TooManyStates};
            }
        } catch (const GiveUp& e) {
            check.reason +=
                (first ? " Fanout Sensitivity stopped. " : " Initial State Reachability stopped. ") + e.reason;
            if (e.requested)
                check.step_limit = std::make_shared<HoldCheck::StepLimit>(
                    first ? "fanout_sensitivity" : "initial_state_reachability", query_.effort, spent(), e.requested,
                    probe ? probe->regs.size() : 0, std::nullopt, query_.max_steps);
        }
    }

    // The capturing registers that can depend on a part of the payload.
    Word readersOf(const Word& part) {
        const std::unordered_set<Bit> bits(part.begin(), part.end());
        const auto reads = [&](Bit x) { return bits.contains(x) || (isOpaque(x) && mayRead(x, part)); };
        Word out;
        if (capture_ == inputs_.capture) {
            size_t first = 0;
            for (const auto& group : inputs_.groups) {
                uint64_t mask = 0;
                for (size_t i = 0; i < group.leaves.size(); ++i)
                    if (reads(group.leaves[i]))
                        mask |= group.readers[i];
                for (; mask; mask &= mask - 1)
                    out.push_back(capture_[first + size_t(std::countr_zero(mask))]);
                first += 64;
            }
        } else {
            // A nested proof can ask about a different receiving register.
            for (const Bit bit : capture_)
                if (std::ranges::any_of(inputsOf(bit), [&](Bit x) { return std::ranges::any_of(leavesOf(x), reads); }))
                    out.push_back(bit);
        }
        return out;
    }

    // Whether no input can keep the word from changing at an edge of its clock.
    bool changesAtEveryEdge() {
        payload_ = word_;
        in_time_ = false;
        try {
            build();
            buildSteps();
            return changeAt(from_) == True;
        } catch (const GiveUp&) {
            return false;
        }
    }

    void trackOnly(const Word& registers) {
        tracked_ = registers;
        tracked_set_ = {registers.begin(), registers.end()};
    }

    // Use the partial model to avoid expanding unrelated control logic.
    bool hasCopies() {
        if (!std::ranges::all_of(clocks_, [&](Bit clock) { return isInput(clock); }))
            return false;
        size_t copies = 0;
        for (const auto& step : steps_)
            for (uint32_t i = 0; i < step.size(); ++i) {
                if (variables_[i].kind != Kind::State)
                    continue;
                const auto j = bdd_->level(step[i]);
                if (j != i && j < variables_.size() && variables_[j].kind == Kind::State &&
                    step[i] == bdd_->variable(j) && ++copies >= MinDelay - 2)
                    return true;
            }
        return false;
    }

    // A long synchronizer can require a separate refinement for every copy.
    // Gather its control cone once. This only proposes registers: the actual
    // clock step functions must establish that a delay is admissible.
    Word delayCone() {
        if (tracked_.size() > MaxDelayCone)
            return {};
        Word bits = tracked_;
        std::unordered_set<Bit> seen(tracked_set_);
        for (size_t i = 0; i < bits.size(); ++i) {
            const Bit bit = bits[i];
            if (!canTrack(bit))
                return {};
            for (const Bit x : inputsOf(bit)) {
                const auto& reads = leavesOf(x);
                if (reads.size() > MaxTracked)
                    return {};
                for (const Bit from : reads)
                    if (isRegister(from) && seen.insert(from).second) {
                        if (bits.size() == MaxDelayCone)
                            return {};
                        bits.push_back(from);
                    }
            }
        }
        return bits;
    }

    // The graph and register levels stay intact. A delay borrows the low
    // interior levels for a counter only during symbolic reachability.
    struct Delay {
        std::vector<uint32_t> levels;
        Fn idle;

        size_t interior() const { return levels.size() - 2; }
        size_t width() const { return std::bit_width(interior()); }

        // Convert a concrete trace state to the search coordinates. Reject
        // a witness that cannot replay the single transition in order.
        void pack(std::vector<Fn>& state) const {
            const Fn head = state[levels.front()], tail = state[levels.back()];
            size_t k = 0;
            while (k < interior() && state[levels[k + 1]] != tail) {
                if (state[levels[k + 1]] != head)
                    throw GiveUp{NoTrace};
                ++k;
            }
            for (size_t i = k + 1; i <= interior(); ++i)
                if (state[levels[i]] != tail)
                    throw GiveUp{NoTrace};
            for (size_t i = 0; i < interior(); ++i)
                state[levels[i + 1]] = idle ^ Fn(i < width() && ((k >> i) & 1));
        }
    };

    // Track the position of one change along a delay line. With m interior
    // stages the first k hold the head value and the remaining m-k the tail
    // value. A new transition before the previous one arrives would invalidate
    // this encoding. Its reachability is checked before using the result.
    Fn encodeDelay(const Delay& delay, size_t clock) {
        const auto& [line, idle] = delay;
        const Fn head = bdd_->variable(line.front()), tail = bdd_->variable(line.back());
        const Fn moving = bdd_->differ(head, tail);
        auto& step = steps_[clock];
        Fn last = True, carry = True;
        for (size_t i = 0; i < delay.width(); ++i) {
            const auto level = line[i + 1];
            const Fn bit = bdd_->variable(level) ^ idle;
            const bool expected = (delay.interior() >> i) & 1;
            last = bdd_->both(last, expected ? bit : bit ^ 1);
            step[level] = bdd_->differ(bit, carry);
            carry = bdd_->both(carry, bit);
        }
        const Fn busy = bdd_->both(moving, last ^ 1);
        for (size_t i = 1; i <= delay.interior(); ++i) {
            const auto level = line[i];
            step[level] = i <= delay.width() ? bdd_->both(busy, step[level]) ^ idle : idle;
        }
        step[line.back()] = bdd_->ite(last, head, tail);
        return bdd_->both(busy, bdd_->differ(step[line.front()], head));
    }

    // Only private, unconditional copies may become counter bits. Keep the
    // first sampler, the output, and any taps visible to the rest of the graph.
    bool compressDelays(Fn from, std::vector<Delay>& delays) {
        if (!std::ranges::all_of(clocks_, [&](Bit clock) { return isInput(clock); }))
            return false;
        const auto n = uint32_t(variables_.size());
        std::vector<uint32_t> successor(n, n);
        std::vector<bool> used(n);
        auto observe = [&](Fn f) {
            for (const auto x : bdd_->support(f))
                used[x] = true;
        };
        for (const auto& capture : captures_) {
            observe(capture.load);
            observe(capture.when);
        }
        observe(may_);
        observe(must_);
        std::vector<std::pair<uint32_t, size_t>> heads;
        for (uint32_t i = 0; i < n; ++i) {
            const auto v = variables_[i];
            if (!isState(v))
                continue;
            if (v.kind == Kind::State && (contains(payload_, v.leaf) || contains(capture_, v.leaf)))
                used[i] = true;
            // An internal stage may advance on only one of the clocks.
            const Fn self = bdd_->variable(i);
            const auto updates = std::ranges::count_if(steps_, [&](const auto& step) { return step[i] != self; });
            for (size_t c = 0; c < clocks_.size(); ++c) {
                const Fn next = steps_[c][i];
                if (next == self)
                    continue;
                if (updates == 1 && v.kind == Kind::State && isRegister(v.leaf) && clockOf(v.leaf) == clocks_[c] &&
                    startOf(v.leaf) && !hasLiveControl(v.leaf) && model_.clocking(v.leaf).gate == BitGraph::True &&
                    model_.clocking(v.leaf).latches.empty()) {
                    const auto j = bdd_->level(next);
                    if (j < n && next == bdd_->variable(j) && variables_[j].kind == Kind::State) {
                        const Bit prev = variables_[j].leaf;
                        if (isRegister(prev) && model_.clocking(prev).edge == model_.clocking(v.leaf).edge &&
                            startOf(prev) == startOf(v.leaf)) {
                            if (successor[j] != n)
                                used[j] = true;
                            successor[j] = i;
                            continue;
                        }
                    }
                    for (const auto j : bdd_->support(next))
                        if (variables_[j].kind == Kind::Choice && variables_[j].by == v.leaf) {
                            heads.emplace_back(i, c);
                            break;
                        }
                }
                observe(next);
            }
        }
        size_t saved = 0;
        Fn overlap = False;
        for (const auto& [head, clock] : heads) {
            std::vector<uint32_t> line{head};
            while (successor[line.back()] != n && (line.size() == 1 || !used[line.back()]))
                line.push_back(successor[line.back()]);
            if (line.size() < MinDelay)
                continue;
            const auto& delay = delays.emplace_back(Delay{std::move(line), Fn(*startOf(variables_[head].leaf))});
            saved += delay.interior() - delay.width();
            overlap = bdd_->either(overlap, encodeDelay(delay, clock));
        }
        if (!saved || tracked_.size() > MaxTracked + saved)
            return false;
        std::vector<Fn> rings;
        if (reach(overlap, from, false, rings))
            return false;
        // No start can reach any predecessor of overlap. Its complement
        // is closed under every step, including every choice of a sampler.
        delay_domain_ = rings.back() ^ 1;
        return true;
    }

    Outcome solve(const Word& payload, bool used, std::string& direct) {
        fanout_.reset();
        payload_ = payload;
        in_time_ = false;
        bool zero = false;
        std::vector<Fn> rings, real;
        bool expanded = false;
        while (true) { // until a verdict, or MaxTracked
            build();
            if (std::exchange(again_, false))
                continue;
            if (may_capture_ == True) {
                if (hidden_ && must_capture_ != True)
                    throw GiveUp{nameOf(captured_) + " reads the payload through " + partName(hidden_) + ".", true};
                // Complementary guards can cover every edge without any
                // individual receiver loading on every edge.
                const auto always = [](const Capture& c) { return c.when == True; };
                if (nested_ || hidden_ || (!query_.diagnose_direct && std::ranges::any_of(captures_, always))) {
                    if (direct.empty())
                        direct = nameOf(captured_) + " captures " + nameOf(payload_[0]) + " at every " +
                                 clockName(to_) + " edge.";
                    if (nested_ || hidden_) {
                        no_condition_ |= !nested_;
                        throw GiveUp{direct, true};
                    }
                    std::erase_if(captures_, always);
                    if (captures_.empty())
                        return Outcome::Unused;
                    captured_ = captures_.back().reader;
                    may_capture_ = False;
                    for (const auto& capture : captures_)
                        may_capture_ = bdd_->either(may_capture_, capture.when);
                    must_capture_ = may_capture_;
                }
            }
            buildSteps();
            if (std::exchange(again_, false))
                continue;
            if (!expanded && allow_delay_ && !query_.schedule && !nested_ && tracked_.size() >= MinDelay &&
                (tried_delay_ || hasCopies())) {
                tried_delay_ = true;
                auto cone = delayCone();
                if (cone.empty())
                    throw GiveUp{TooManyStates, true};
                trackOnly(cone);
                expanded = true;
                continue;
            }
            // Revalidate on every rebuild, including subsequent parts of a bus.
            std::vector<Delay> delays;
            std::vector<std::vector<Fn>> exactSteps;
            if (expanded) {
                exactSteps = steps_;
                if (!compressDelays(start(false), delays))
                    throw GiveUp{"The synchronizer cannot be represented by a single delay.", true};
            }
            // First look for a violation after a stable start. The payload's
            // reset value matters only if an earlier change could reach a
            // capture before the first receiving edge.
            phase_ = "reachability";
            Fn from = start(zero);
            bool reachable = reach(may_, from, false, rings);
            bool needsReset = false;
            if (!reachable && !zero) {
                const auto dirty = levelsOf([](const Variable& v) { return v.kind == Kind::Dirty; });
                const Fn anyStart = bdd_->exists(from, dirty);
                if (bdd_->both(rings.back(), anyStart) != False) {
                    if (payloadSettled())
                        needsReset = !held_in_reset_.empty();
                    else {
                        from = anyStart;
                        reachable = reach(may_, from, false, rings);
                    }
                }
            }
            if (!reachable) {
                if (in_time_)
                    throw GiveUp{doubt_};
                if (zero)
                    return Outcome::StartDependent;
                checkSynchronizers();
                if (std::exchange(again_, false))
                    continue;
                noteAssumptions();
                if (needsReset)
                    for (const Bit bit : payload_)
                        if (!isReset(bit))
                            addName(settling_, nameOf(bit));
                return used || exercised(from) ? Outcome::Held : Outcome::Unused;
            }
            const bool exact = isExact(); // then the second search would repeat the first
            if (exact)
                real = rings;
            if (exact || reach(must_, from, true, real, rings.size())) {
                const Fn known = start(true);
                if (bdd_->both(real.back(), known) == False) {
                    nameStarts(bdd_->both(real.back(), from));
                    zero = true;
                    continue;
                }
                if (payload.size() == 1 && !nested_) {
                    if (readsApart() && !isTracked(payload[0])) { // then the trace needs its value
                        tracked_.push_back(payload[0]);
                        tracked_set_.insert(payload[0]);
                        continue;
                    }
                    phase_ = "witness";
                    // Establish clock feasibility before following untracked
                    // registers for a candidate we could never replay.
                    checkClocks(real.size());
                    static constexpr std::array<size_t, 5> opposite{0, 2, 1, 2, 0};
                    std::span<const size_t> order;
                    if (clock_replay_) {
                        if (!delays.empty() || !replayOpposite(real, opposite))
                            return Outcome::Changes;
                        order = opposite;
                    }
                    resets_off_.clear();
                    named_resets_.clear();
                    settling_.clear();
                    kept_.clear();
                    chosen_ = {};
                    initial_values_ = false;
                    noteAssumptions();
                    kept_.clear(); // the trace has a value for each
                    const auto left = effort_;
                    if (!delays.empty())
                        steps_.swap(exactSteps);
                    writeTrace(real, known, delays, delays.empty() ? steps_ : exactSteps, order);
                    opposite_replay_ = !order.empty();
                    if (divider_ && !replayDivider(*divider_)) {
                        clock_replay_ = divider_->blocked;
                        doubt_ = divider_->reason;
                        if (divider_->blocked->cycle)
                            explainDriver(divider_->edge, *divider_->blocked);
                        return Outcome::Changes;
                    }
                    noteStarts();
                    effort_ = left; // what follows does not depend on the length of the trace
                    if (!doubt_.empty() && !std::exchange(in_time_, true))
                        continue;
                }
                return Outcome::Changes;
            }
            phase_ = "refinement";
            refine(rings, real, from);
        }
    }

    // A proof says nothing when no transfer happens for any part of the payload.
    bool exercised(Fn from) {
        std::vector<Fn> rings;
        if (!reach(may_capture_, from, false, rings)) {
            unreachable_capture_ = true;
            unused_ = "No capture of " + nameOf(payload_[0]) + " is reachable from the start.";
            return false;
        }
        Fn changes = False;
        for (const Bit clock : clocks_)
            changes = bdd_->either(changes, bdd_->both(clock == from_ ? source_turn_ : dest_turn_, changeAt(clock)));
        if (!reach(changes, from, false, rings)) {
            unused_ = nameOf(payload_[0]) + " never changes after the start.";
            return false;
        }
        return true;
    }

    // ── Paths ──

    // A value for every state variable, as constants to compose with.
    std::vector<Fn> pickState(Fn f) const {
        auto out = pickValues(f);
        for (uint32_t level = 0; level < variables_.size(); ++level)
            if (isState(variables_[level]) && out[level] == None)
                out[level] = False;
        return out;
    }
    std::vector<Fn> pickValues(Fn f) const {
        std::vector<Fn> out(variables_.size(), None);
        for (const auto& [level, value] : bdd_->shortest(f))
            out[level] = Fn(value);
        return out;
    }

    std::vector<Fn> valuesOf(const std::vector<Fn>& state, const std::vector<Fn>& picked, std::vector<Fn> rest) const {
        for (uint32_t level = 0; level < variables_.size(); ++level)
            if (state[level] != None)
                rest[level] = state[level];
            else if (picked[level] != None)
                rest[level] = picked[level];
        return rest;
    }
    // The state after a step whose other variables have the values `picked`, or else those of `rest`.
    std::vector<Fn> advance(const std::vector<Fn>& state, const std::vector<Fn>& step, const std::vector<Fn>& picked,
                            const std::vector<Fn>& rest) {
        const auto all = valuesOf(state, picked, rest);
        std::vector<Fn> out(variables_.size(), None);
        for (uint32_t level = 0; level < variables_.size(); ++level)
            if (state[level] != None)
                out[level] = bdd_->compose(step[level], all);
        return out;
    }
    // What a step from one state must choose to get into `target`.
    Fn stepInto(Fn target, const std::vector<Fn>& state, const std::vector<Fn>& step) {
        std::vector<Fn> next(step.size(), None);
        for (uint32_t level = 0; level < step.size(); ++level)
            if (step[level] != None)
                next[level] = bdd_->compose(step[level], state);
        return bdd_->compose(target, next);
    }

    // A spurious trace can keep moving one stage back along an acknowledgement
    // loop. Track both directions together. These are only candidates for
    // refinement: the step functions still check every load, clock and reset.
    void addFeedback(Word& bits) {
        if (nested_ || tracked_.size() < 4 || query_.sync_stages != 2)
            return;
        constexpr size_t MaxExtra = 24;
        const auto chain = [&](Bit last, Bit clock, Bit foreign) -> Word {
            if (!canTrack(last) || model_.clocking(last).edge != clock)
                return {};
            auto first = registersOf(model_.ungated(last));
            if (first.size() != 1 || first[0] == last || !canTrack(first[0]) || model_.clocking(first[0]).edge != clock)
                return {};
            auto source = registersOf(model_.ungated(first[0]));
            if (source.size() != 1 || !canTrack(source[0]) || model_.clocking(source[0]).edge != foreign)
                return {};
            return {last, first[0], source[0]};
        };
        if (std::ranges::none_of(bits, [&](Bit x) { return !chain(x, from_, to_).empty(); }))
            return;

        Word extra;
        const auto add = [&](Bit x) {
            if (!isTracked(x) && !contains(bits, x) && !contains(extra, x))
                extra.push_back(x);
        };
        std::unordered_set<Bit> seen;
        for (const Bit reader : tracked_) {
            if (model_.clocking(reader).edge != from_)
                continue;
            const auto controls = registersOf(model_.ungated(reader));
            if (controls.size() > MaxTracked)
                return;
            for (const Bit control : controls) {
                if (!seen.insert(control).second)
                    continue;
                if (seen.size() > MaxTracked)
                    return;
                const auto ack = chain(control, from_, to_);
                if (ack.empty())
                    continue;
                const auto inputs = registersOf(model_.ungated(ack.back()));
                if (inputs.size() > MaxTracked)
                    return;
                for (const Bit x : inputs) {
                    const auto req = chain(x, to_, from_);
                    if (req.empty() || !contains(registersOf(model_.ungated(req.back())), control))
                        continue;
                    for (const Bit bit : ack)
                        add(bit);
                    for (const Bit bit : req)
                        add(bit);
                    if (extra.size() > MaxExtra)
                        return;
                }
            }
        }
        if (extra.empty())
            return;
        // Track launch inputs that the abstraction currently allows to
        // differ between the data and another reader of the same register.
        std::unordered_map<Bit, Bit> readers;
        for (const auto& v : variables_) {
            if (v.kind != Kind::Register || !v.by || v.after)
                continue;
            auto [it, fresh] = readers.try_emplace(v.leaf, v.by);
            if (!fresh && (contains(payload_, it->second) || contains(payload_, v.by)) && canTrack(v.leaf) &&
                model_.clocking(v.leaf).edge == from_)
                add(v.leaf);
            if (extra.size() > MaxExtra)
                return;
        }
        if (extra.size() + bits.size() + tracked_.size() <= MaxTracked)
            bits.insert(bits.end(), extra.begin(), extra.end());
    }

    // `rings` holds the states that may reach the target and `real` the ones
    // that do for every hidden value. Follows a path through states that are
    // only in the first, and tracks the registers that decide one of its steps:
    // the step with the fewest, as controls are fewer than the bits of a word.
    void refine(const std::vector<Fn>& rings, const std::vector<Fn>& real, Fn from) {
        const auto free = levelsOf(isFree);
        auto state = pickState(bdd_->both(rings.back(), from));
        std::vector<Fn> needs; // by step: the hidden values that allow it
        for (size_t k = rings.size() - 1;; --k) {
            if (k == 0) {
                needs.push_back(bdd_->exists(bdd_->compose(may_, state), free));
                break;
            }
            const Fn sure = real[std::min(k, real.size()) - 1];
            Fn need = False, safe = False;
            std::vector<Fn> doubtful;
            for (const auto& step : steps_) {
                const Fn any = stepInto(rings[k - 1], state, step), good = stepInto(sure, state, step);
                need = bdd_->either(need, bdd_->exists(any, free));
                safe = bdd_->either(safe, bdd_->exists(withoutLate(good, true), free));
                doubtful.push_back(bdd_->both(any, good ^ 1));
            }
            needs.push_back(need);
            size_t c = 0;
            Fn picked = False;
            for (; c < steps_.size() && picked == False; ++c)
                picked = bdd_->both(doubtful[c], safe ^ 1);
            if (picked == False)
                break;
            state = advance(state, steps_[c - 1], pickValues(picked), std::vector<Fn>(variables_.size(), False));
        }
        std::string obstacle;
        std::vector<Bit> fewest;
        for (; !needs.empty(); needs.pop_back()) {
            const Fn need = needs.back();
            if (need == True)
                continue;
            // All the registers that decide the step if they are few, else enough to refute it.
            auto levels = bdd_->support(need);
            if (levels.size() > 8) {
                levels.clear();
                for (const auto& [level, value] : bdd_->shortest(need ^ 1))
                    levels.insert(level);
            }
            std::vector<Bit> deciding;
            for (const auto level : levels) {
                const auto v = variables_[level];
                if (v.kind != Kind::Register || !canTrack(v.leaf)) {
                    if (obstacle.empty())
                        obstacle = v.kind == Kind::Register ? nameOf(v.leaf) + " has " + problemOf(v.leaf)
                                                            : "The transfer depends on " + partName(v.leaf);
                } else if (!contains(deciding, v.leaf)) {
                    deciding.push_back(v.leaf);
                }
            }
            if (!deciding.empty() && (fewest.empty() || deciding.size() < fewest.size()))
                fewest = std::move(deciding);
        }
        if (!fewest.empty()) {
            addFeedback(fewest);
            tracked_.insert(tracked_.end(), fewest.begin(), fewest.end());
            tracked_set_.insert(fewest.begin(), fewest.end());
            if (tracked_.size() > MaxTracked)
                throw GiveUp{"The transfer depends on more than " + std::to_string(MaxTracked) + " register bits."};
            return;
        }
        if (obstacle.empty() && hidden_)
            obstacle = nameOf(captured_) + " reads the payload through " + partName(hidden_);
        for (const auto& v : variables_)
            if (obstacle.empty() && v.kind == Kind::Unknown)
                obstacle = "The transfer depends on " + partName(v.leaf);
        throw GiveUp{obstacle.empty() ? "The search did not converge." : obstacle + "."};
    }

    void nameStarts(Fn states) {
        start_names_.clear();
        for (const auto& [level, value] : bdd_->shortest(states))
            if (const auto& v = variables_[level]; v.kind == Kind::State && isRegister(v.leaf) && !startOf(v.leaf))
                addName(start_names_, bitName(v.leaf));
        if (start_names_.empty())
            start_names_.push_back(nameOf(payload_[0]));
    }

    // ── Synchronizers ──

    // Whether a value can change close to the clock edge at which a register reads it.
    bool isForeign(Bit source, Bit reader) {
        if (canTrack(source) && clockOf(source) == clockOf(reader))
            return source != reader && changesLate(source);
        return !query_.synchronous(*model_.clocking(reader).block, *model_.clocking(source).block);
    }
    // Whether an input or a register of another clock can set or clear a register at any time,
    // at once or through other registers of its clock. An input that is a reset by name does not:
    // the next round has it among the resets.
    bool changesLate(Bit r) {
        const auto [it, added] = late_.try_emplace(r, false);
        if (!added)
            return it->second;
        Word via{r};
        for (size_t i = 0; i < via.size(); ++i)
            for (const Bit control : model_.clocking(via[i]).controls)
                if (isLive(control))
                    for (const Bit x : leavesOf(control)) {
                        if (isFixed(x) || contains(via, x))
                            continue;
                        if (isInput(x) && isNamed(x) && !contains(other_controls_, control)) {
                            other_controls_.push_back(control);
                            again_ = true;
                            continue;
                        }
                        if (!isRegister(x) || !canTrack(x) || clockOf(x) != clockOf(r))
                            return it->second = true;
                        via.push_back(x);
                    }
        return false;
    }
    // Whether one of the transfers accounts for what a register reads.
    bool isCovered(Bit source, Bit reader) const {
        return std::ranges::any_of(
            transfers_, [&](const Transfer& t) { return contains(t.capture, reader) && contains(t.payload, source); });
    }

    // The registers of other clocks that a function reads for one register, or
    // nothing when it reads logic that is not modelled and can depend on them.
    std::optional<std::vector<Bit>> foreignSources(Fn f, Bit reader) {
        std::set<Bit> out;
        for (const auto level : bdd_->support(f)) {
            const auto v = variables_[level];
            // A digital sample still crosses domains even when no old/new
            // choice is needed to represent it.
            if (v.kind == Kind::Choice || v.kind == Kind::Register ||
                (query_.schedule && !nested_ && v.kind == Kind::State && isRegister(v.leaf))) {
                if (isForeign(v.leaf, reader))
                    out.insert(v.leaf);
            } else if (v.kind == Kind::Unknown || (v.kind == Kind::Probe && !isRegister(v.leaf))) {
                const auto& from = sourcesOf(v.leaf);
                if (from.unknown)
                    return std::nullopt;
                for (const Bit source : from.registers)
                    if (isForeign(source, reader))
                        out.insert(source);
            }
        }
        return std::vector<Bit>(out.begin(), out.end());
    }

    // The search lets a synchronizer settle to the old or the new value. That
    // only covers a flop that copies one bit of the other clock, and whose
    // output nothing uses before the required number of stages. Registers that
    // read such bits through logic need them held, like the payload.
    void checkSynchronizers() {
        // By the clock of the reader, or the latch in its clock gate, and by that of the source.
        std::map<std::pair<Bit, Bit>, std::pair<std::set<Bit>, Word>> decoded;
        auto uncovered = [&](Fn f, Bit reader) {
            auto sources = foreignSources(f, reader);
            if (!sources)
                throw GiveUp{bitName(reader) + " depends on logic that is not modelled and can read another clock."};
            std::erase_if(*sources, [&](Bit x) { return isCovered(x, reader); });
            return *sources;
        };
        auto decode = [&](Bit by, const std::vector<Bit>& sources, Bit reader) {
            for (const Bit x : sources) {
                auto& [word, readers] = decoded[{by, canTrack(x) ? clockOf(x) : x}];
                word.insert(x);
                if (readers.empty() || readers.back() != reader)
                    readers.push_back(reader);
            }
        };
        for (const Bit reader : loaded_) {
            const auto& latches = model_.clocking(reader).latches;
            for (const auto& [latch, open] : latches) {
                View by{latch, clockOf(reader)};
                decode(latch, uncovered(valueOf(open, by), reader), reader);
            }
            const Fn load = dataOf(reader);
            const auto sources = uncovered(load, reader);
            if (sources.empty())
                continue;
            View view{reader, clockOf(reader)};
            bool own = false;
            const Fn source = sources.size() == 1 ? leafValue(sources.front(), view, own) : None;
            if (source != None && copies(load, source)) {
                const bool direct = (load >> 1) == (source >> 1);
                const auto early = usedEarly(reader, 1, direct && latches.empty() ? sources.front() : 0);
                if (early.empty())
                    continue;
                if (direct) {
                    if (latches.empty())
                        throw EarlyUse{{early}};
                    unsafe_[reader] = early; // unless the gate only opens while the source is held
                }
            }
            decode(clockOf(reader), sources, reader);
        }
        for (const auto& [clocks, words] : decoded)
            transfers_.push_back({{words.first.begin(), words.first.end()}, words.second});
        // Of a longer synchronizer the search may need the later stages alone.
        for (const Bit reader : loaded_)
            if (const int depth = stagesOf(reader, false); depth > 1)
                if (const auto early = usedEarly(reader, depth); !early.empty())
                    throw EarlyUse{{early}};
        // A pulse of combinational logic can trigger an asynchronous control.
        for (const auto& [key, value] : after_)
            for (const Bit control : model_.clocking(key.first).controls)
                if (!forced_off_.contains(control) &&
                    std::ranges::count_if(leavesOf(control), [&](Bit x) { return !isFixed(x); }) > 1)
                    throw GiveUp{"Combinational logic drives the asynchronous control of " + bitName(key.first) + "."};
        if (!nested_)
            checkCondition();
    }

    struct Capture {
        Bit reader;
        Fn load, when; // what it loads, and when that surely depends on the payload
    };

    // Check the pin only during structural review. Its value stays free
    // throughout the reachability search, including under backpressure.
    bool localInput(const Variable& v, Bit reader) {
        if (!query_.local_input_clock || v.kind != Kind::Input)
            return false;
        const auto* block = model_.clocking(reader).block;
        const auto& pin = g_.leafOf(v.leaf);
        if (!block || !pin.symbol || query_.is_clock(*pin.symbol, pin.bit))
            return false;
        const auto clock = query_.local_input_clock(*pin.symbol, *block);
        if (clock.empty())
            return false;
        local_inputs_.insert("SGDC input " + pin.symbol->getHierarchicalPath() + " is launched by " + clock + ".");
        return true;
    }

    // A declared enable cannot vouch for a foreign bit that also qualifies
    // the load, even one in the payload. Require a copy with local feedback.
    bool guardedCopy(const Capture& capture, const std::set<uint32_t>& support) {
        Fn data = None, feedback = None;
        for (const auto level : support) {
            const auto& v = variables_[level];
            if (v.kind == Kind::Probe) {
                if (data != None || !isRegister(v.leaf))
                    return false;
                data = bdd_->variable(level);
            } else if (v.leaf == capture.reader) {
                feedback = bdd_->variable(level);
            } else if (!isInput(v.leaf) && (!isRegister(v.leaf) || !canTrack(v.leaf) || clockOf(v.leaf) != to_))
                return false;
        }
        if (data == None || feedback == None)
            return false;
        for (const auto level : bdd_->support(capture.when))
            if (variables_[level].leaf == capture.reader)
                return false;
        return capture.load == bdd_->ite(capture.when, data, feedback);
    }

    // Notes what the capture reads besides the payload if that is not settled. More registers of
    // another clock can be a part of the word, or a register can have captured a word before. That
    // needs a proof as well.
    void checkCondition() {
        // So does the gate of its clock. The registers that open it run on the clock itself or on what it gates.
        if (!isInput(to_) && !isRegister(to_)) {
            const auto from = sourcesOf(to_).registers;
            for (const Bit r : from)
                if (!canTrack(r) || (clockOf(r) != to_ && !contains(leavesOf(to_), clockOf(r) & ~Bit(1))) ||
                    stagesOf(r, true) < query_.sync_stages)
                    addUnsettled(r);
            // One of the inputs is the clock.
            auto pins = leavesOf(to_);
            std::erase_if(pins, [&](Bit x) { return !isInput(x) || isFixed(x); });
            auto gates = pins;
            std::erase_if(gates, [&](Bit x) { return query_.is_clock(*g_.leafOf(x).symbol, g_.leafOf(x).bit); });
            for (const Bit x : gates.empty() && pins.size() > 1 ? pins : gates)
                addUnsettled(x);
        }
        const auto readers = readersOf(word_);
        for (const auto& capture : captures_) {
            const auto support = bdd_->support(capture.load);
            bool usesLocalInput = false;
            for (const auto level : support) {
                const auto v = variables_[level];
                if (v.kind == Kind::Dirty || contains(readers, v.leaf) || contains(word_, v.leaf))
                    continue;
                if (isInput(v.leaf) && !isFixed(v.leaf)) {
                    if (localInput(v, capture.reader))
                        usesLocalInput = true;
                    else
                        addUnsettled(v.leaf);
                } else if (isRegister(v.leaf) && canTrack(v.leaf) && !isForeign(v.leaf, capture_[0]) &&
                           stagesOf(v.leaf, true) < query_.sync_stages)
                    early_.insert(v.leaf);
                else if (!isRegister(v.leaf) && !isInput(v.leaf))
                    unsettled_[partName(v.leaf)];
            }
            // The structural verdict covers the whole word. A declared
            // permit on one lane cannot justify a different capture on another.
            guarded_copies_ = guarded_copies_ && usesLocalInput && guardedCopy(capture, support);
            const auto sources = foreignSources(capture.load, capture_[0]);
            if (!sources)
                unsettled_["logic that is not modelled"];
            else
                std::ranges::copy_if(*sources, std::inserter(others_read_, others_read_.end()),
                                     [&](Bit x) { return !contains(word_, x) && !contains(readers, x); });
        }
    }
    void addUnsettled(Bit leaf) { unsettled_[nameOf(leaf)].push_back(leaf); }

    // What a register loads from its data input, with its own asynchronous controls inactive and its
    // clock gate open.
    Fn dataOf(Bit leaf) {
        if (!hasLiveControl(leaf) && model_.clocking(leaf).latches.empty())
            return loads_.at(leaf);
        View view{leaf, clockOf(leaf)};
        view.apart = true;
        for (const Bit c : model_.clocking(leaf).controls)
            if (!BitGraph::isConstant(c))
                view.memo.emplace(c >> 1, Fn(c & 1));
        return valueOf(model_.ungated(leaf), view);
    }

    // Whether a register loads `source`. Its own clock domain can select something else
    // instead, for a synchronized reset or a clock enable.
    bool copies(Fn load, Fn source) {
        const Fn reads = reading(load, source);
        return reads != False && (bdd_->both(reads, bdd_->differ(load, source)) == False ||
                                  bdd_->both(reads, bdd_->differ(load, source ^ 1)) == False);
    }
    // When the result of `f` depends on `source`.
    Fn reading(Fn f, Fn source) {
        std::vector<bool> given(variables_.size());
        for (const auto level : bdd_->support(source))
            given[level] = true;
        return bdd_->both(bdd_->exists(f, given), bdd_->exists(f ^ 1, given));
    }

    // Why a value that has passed `depth` flops since it left another clock is not settled where it
    // is used, or nothing.
    std::string usedEarly(Bit stage, int depth, Bit source = 0) {
        for (; depth < query_.sync_stages; ++depth) {
            const Fn output = currentOf(stage);
            const auto level = bdd_->level(output);
            const auto controls = [&](Bit other) { // without a clock edge in between
                return std::ranges::any_of(model_.clocking(other).controls,
                                           [&](Bit c) { return isLive(c) && contains(leavesOf(c), stage); });
            };
            const auto gates = [&](Bit other) { // through a latch that samples on its own
                return std::ranges::any_of(model_.clocking(other).latches,
                                           [&](const auto& x) { return contains(leavesOf(x.second), stage); });
            };
            std::vector<Bit> readers;
            for (const Bit other : loaded_)
                if (other != stage && (controls(other) || bdd_->support(loads_.at(other)).contains(level)))
                    readers.push_back(other);
            for (const auto& capture : captures_)
                if (bdd_->support(capture.load).contains(level))
                    readers.push_back(0);
            if (readers.empty())
                break;
            if (readers.size() > 1 || readers[0] == 0 || isForeign(stage, readers[0]) || controls(readers[0]) ||
                gates(readers[0]) || !copies(dataOf(readers[0]), output)) {
                auto reason = bitName(stage) + " is used after " + std::to_string(depth) + " synchronizer stage" +
                              (depth > 1 ? "s" : "") + ", fewer than the required " +
                              std::to_string(query_.sync_stages) + ".";
                // An early stage can feed parallel copies even when the
                // payload capture itself uses only the second stage.
                std::vector<std::string> samplers;
                for (const Bit reader : readers)
                    if (reader && loads_.at(reader) >> 1 == output >> 1 && clockOf(reader) == clockOf(stage))
                        samplers.push_back(bitName(reader));
                if (source && depth == 1 && !nested_ && readers.size() == 2 && samplers.size() == 2 &&
                    clockOf(stage) == to_ && clockOf(source) == from_)
                    fanout_ = Fanout{source, stage, {readers[0], readers[1]}};
                if (samplers.size() > 1) {
                    std::ranges::sort(samplers);
                    reason += " " + list(samplers, 4) + " sample " + bitName(stage) +
                              " on the same clock edge and can resolve to different values.";
                }
                return reason;
            }
            // The value can also settle in the stage itself, after the next one has read something else.
            const Fn keeps = reading(loads_.at(stage), output);
            if (clockOf(stage) == clockOf(readers[0])
                    ? bdd_->both(keeps, reading(loads_.at(readers[0]), output)) != False
                    : keeps != False || !contains(leavesOf(clockOf(readers[0])), clockOf(stage) & ~Bit(1)))
                return bitName(stage) + " can keep a value of another clock while " + bitName(readers[0]) +
                       " reads it.";
            stage = readers[0];
        }
        return "";
    }

    // The flops that a value has passed since it left another clock, or with `pins` an input pin, up
    // to the required number. A register that reads a held word is settled as well.
    int stagesOf(Bit leaf, bool pins) {
        std::set<Bit> stage{leaf};
        for (int depth = 1; depth < query_.sync_stages; ++depth) {
            std::set<Bit> sources;
            for (const Bit r : stage) {
                if (!canTrack(r) || changesLate(r) || (pins && sampledPin(r)))
                    return depth;
                Word reads{model_.ungated(r)};
                for (const auto& [latch, open] : model_.clocking(r).latches)
                    reads.push_back(open);
                for (const Bit read : reads) {
                    const auto& from = sourcesOf(read);
                    if (from.unknown)
                        return depth;
                    effort_.spend(from.registers.size());
                    for (const Bit x : from.registers)
                        if (!isForeign(x, r))
                            sources.insert(x);
                        else if (!isCovered(x, r))
                            return depth;
                }
            }
            stage = std::move(sources);
        }
        return query_.sync_stages;
    }
    bool isSettled(Bit leaf) {
        const auto [it, added] = settled_.try_emplace(leaf, false);
        if (added)
            it->second = stagesOf(leaf, false) == query_.sync_stages;
        return it->second;
    }

    // The registers that read another clock through logic rely on transfers of
    // their own. All of them hold together: the first bad capture of any of them
    // would be found before it can mislead the others.
    bool allHeld(size_t first, HoldCheck* report = nullptr) {
        for (size_t i = first; i < transfers_.size(); ++i) {
            const auto transfer = transfers_[i]; // decide can append more transfers
            if (i > 0 && query_.is_quasi_static && !transfer.payload.empty() &&
                std::ranges::all_of(transfer.payload,
                                    [&](Bit bit) {
                                        return isRegister(bit) && !contains(query_.payload, bit) &&
                                               !contains(query_.capture, bit);
                                    }) &&
                query_.is_quasi_static(g_, transfer.payload, true)) {
                // One clock pair can group several independent CSR symbols.
                for (const Bit bit : transfer.payload) {
                    const auto& symbol = *g_.leafOf(bit).symbol;
                    addName(quasi_static_assumed_, model_.value(symbol).size() == 1 ? nameOf(bit) : bitName(bit));
                }
                continue;
            }
            bool changed = false;
            try {
                const auto outcome = decide(transfer);
                if (outcome == Outcome::Held || outcome == Outcome::Unused)
                    continue;
                changed = outcome == Outcome::Changes;
            } catch (const GiveUp&) {
                // An inconclusive search cannot identify a changed lane.
            }
            if (report) {
                if (changed && payload_.size() == 1 && readers_.size() == 1) {
                    const auto& source = g_.leafOf(payload_.front());
                    const auto& dest = g_.leafOf(readers_.front());
                    if (source.symbol && dest.symbol)
                        report->dependency_check = std::make_shared<HoldCheck::DependencyCheck>(
                            source.symbol->getHierarchicalPath(), BitModel::selectOf(*source.symbol, source.bit),
                            dest.symbol->getHierarchicalPath(), BitModel::selectOf(*dest.symbol, dest.bit));
                    report->reason = "A dependent transfer may change late. " + describe({payload_, readers_});
                } else {
                    report->reason = describe(transfer);
                }
            }
            return false;
        }
        return true;
    }
    // Whether registers capture bits of another clock only while those are held.
    bool captureHeld(const std::set<Bit>& word, const Word& readers) {
        const auto first = transfers_.size();
        transfers_.push_back({{word.begin(), word.end()}, readers});
        return allHeld(first);
    }
    std::string describe(const Transfer& transfer) {
        const Bit reader = transfer.capture[0];
        const auto& from = sourcesOf(model_.ungated(reader)).registers;
        const auto at = std::ranges::find_if(transfer.payload, [&](Bit x) { return from.contains(x); });
        const bool gate = at == transfer.payload.end();
        if (const auto it = unsafe_.find(reader); !gate && it != unsafe_.end())
            return it->second;
        const Bit source = gate ? transfer.payload[0] : *at;
        const bool late = canTrack(source) && clockOf(source) == clockOf(reader);
        return (gate ? "The clock gate of " : "") + bitName(reader) + " reads " + bitName(source) +
               (late ? ", which can change between two clock edges," : " of another clock") +
               (gate ? " without a synchronizer." : " through logic, not through a synchronizer.");
    }

    // ── Trace ──

    // Fixed mux arms 0 and 1 make the output equal its selector for one
    // witness. A selector may also feed a different D pin as data.
    bool controlOnly(Bit source, Bit reader) const {
        const auto* edge = query_.witness_edge;
        if (!edge || edge->bit_mapping_missing || edge->bit_mapping_partial ||
            std::ssize(query_.payload) != edge->source->bitSpan() ||
            std::ssize(query_.capture) != edge->dest->bitSpan())
            return false;
        const auto src = std::ranges::find(query_.payload, source) - query_.payload.begin();
        const auto dst = std::ranges::find(query_.capture, reader) - query_.capture.begin();
        bool control = false;
        for (const auto& r : edge->bit_routes) {
            if (!r.connects(int(src), int(dst)))
                continue;
            if (!r.control)
                return false;
            control = true;
        }
        return control;
    }

    // The final search predicate is a union of readers. Observe the one
    // enabled by this witness without allocating BDD nodes or spending effort.
    std::pair<Bit, bool> witnessReader(const std::vector<Fn>& values) const {
        const Bit source = payload_[0];
        auto evaluate = [&](Fn fn, Bit reader = 0, Fn data = None, Fn prior = None) -> Fn {
            while (fn > True) {
                const auto level = bdd_->level(fn);
                const auto& v = variables_[level];
                Fn value = values[level];
                if (v.kind == Kind::Probe) {
                    if (v.leaf != source)
                        return None;
                    value = data;
                    if (v.by) {
                        // A gate latch may still see the old value while
                        // the D input sees the changed one.
                        const auto old = std::ranges::find_if(missed_, [&](const auto& read) {
                            return std::get<0>(read) == v.by && std::get<1>(read) == source;
                        });
                        if (old == missed_.end())
                            return None;
                        value = Fn(std::get<2>(*old));
                    }
                } else if (reader && v.leaf == reader && (v.kind == Kind::State || v.kind == Kind::Register)) {
                    value = prior;
                }
                if (value > True)
                    return None;
                fn = value == True ? bdd_->high(fn) : bdd_->low(fn);
            }
            return fn;
        };
        const auto active = std::ranges::find_if(captures_, [&](const Capture& c) { return evaluate(c.when) == True; });
        if (active == captures_.end())
            return {0, false};
        // A conditional clear or set can look like a copy for one previous
        // receiver value. Require identity for both values of its feedback.
        for (const Fn prior : {False, True})
            for (const Fn data : {False, True})
                if (evaluate(active->load, active->reader, data, prior) != data)
                    return {active->reader, false};
        return {active->reader, true};
    }

    // Follows the registers that the search left out as well, so that the RTL can repeat the
    // trace from its start values: in each step an input is 0 unless the step lists it.
    void writeTrace(const std::vector<Fn>& rings, Fn from, const std::vector<Delay>& delays,
                    const std::vector<std::vector<Fn>>& searchSteps, std::span<const size_t> order) {
        trace_.clear();
        edge_order_.clear();
        window_.reset();
        size_t previousClock = 0, firstChange = 0;
        doubt_.clear();
        ticks_.clear();
        joined_.clear();
        changes_.clear();
        needed_.clear();
        auto state = pickState(bdd_->both(rings.back(), from));
        auto others = startOfOthers(state);
        // The steps read no pin that only sets or clears registers outside the state, but the trace lists it.
        for (const Bit leaf : followed_)
            for (const Bit control : model_.clocking(leaf).controls)
                for (const Bit x : leavesOf(control))
                    if (isLive(control) && isInput(x) && !isClock(x) && !isFixed(x)) {
                        variable({Kind::Input, x});
                        variable({Kind::Input, x, 0, true});
                    }
        state.resize(variables_.size(), None);
        for (auto& step : steps_)
            step.resize(variables_.size(), None);
        for (uint32_t level = 0; level < variables_.size(); ++level)
            if (const auto& v = variables_[level]; v.kind == Kind::State && !startOf(v.leaf))
                owed_[v.leaf] = {{v.leaf, state[level] == True, false}};
        // An input is 0 before the first step as well, or 1 if 0 sets or clears a register.
        std::vector<Fn> picked(variables_.size(), None), last;
        keepPins(state, others, std::vector<Fn>(variables_.size(), True), picked);
        for (uint32_t level = 0; level < variables_.size(); ++level)
            if (variables_[level].kind == Kind::Input)
                picked[level] = picked[atEdge(level)];
        std::vector<std::pair<size_t, size_t>> pin_levels;
        if (query_.collect_waveform) {
            waveform_ = std::make_shared<HoldWaveform>();
            waveform_->registers.push_back(bitName(payload_[0]));
            waveform_->initial = waveState(state, others, true);
            for (const auto& v : variables_) {
                if (v.kind != Kind::Input || v.by)
                    continue;
                const auto pin = levels_.find({Kind::Input, v.leaf});
                if (v.after && pin != levels_.end())
                    continue;
                const auto after = levels_.find({Kind::Input, v.leaf, 0, true});
                waveform_->pins.push_back(bitName(v.leaf));
                pin_levels.emplace_back(pin == levels_.end() ? None : pin->second,
                                        after == levels_.end() ? None : after->second);
            }
        }
        const auto record = [&](Bit clock, bool changed, std::string values) {
            auto& step = waveform_->steps.emplace_back(clock == from_, clock == to_, changed, std::move(values));
            step.opposite_edge = !order.empty() && clock == (to_ ^ 1);
            for (const auto& [pin, after] : pin_levels) {
                const Fn value = pin == None ? None : picked[pin];
                step.inputs += waveValue(value);
                step.after += waveValue(after == None || picked[after] == None ? value : picked[after]);
            }
        };
        auto pick = [&](Fn f) {
            last = picked;
            auto hidden = unlisted(state, others, others);
            std::vector<Fn> alike(variables_.size(), None), guess = alike;
            std::vector<bool> open(variables_.size());
            for (uint32_t level = 0; level < variables_.size(); ++level) {
                const auto& v = variables_[level];
                if (v.kind == Kind::Register &&
                    (v.after || !others.contains(v.leaf) || (owed_.contains(v.leaf) && !contains(payload_, v.leaf)))) {
                    open[level] = true;
                    guess[level] = std::exchange(hidden[level], None);
                }
                if (v.kind == Kind::Choice)
                    alike[level] = hidden[level];
                if (isState(v) || isFree(v))
                    hidden[level] = None;
            }
            f = bdd_->compose(withoutLate(f, true), hidden);
            // Rather a step that does not depend on a register whose value is not known.
            const Fn sure = bdd_->forall(f, open), some = sure != False ? sure : bdd_->compose(f, guess);
            if (some == False)
                return false;
            // Rather a step before which no input of an asynchronous control changes, and in which all
            // registers read the same value of a signal.
            Fn best = some;
            auto kept = std::vector<Fn>(variables_.size(), None);
            for (uint32_t level = 0; level < variables_.size(); ++level)
                if (const auto& v = variables_[level]; v.kind == Kind::Input && v.after) {
                    auto one = std::vector<Fn>(variables_.size(), None);
                    const Fn value = one[atEdge(level)] = Fn(last[level] == True);
                    if (const Fn better = bdd_->compose(best, one); better != False) {
                        best = better;
                        kept[atEdge(level)] = value;
                    }
                }
            for (uint32_t level = 0; level < variables_.size(); ++level)
                if (variables_[level].kind == Kind::Input)
                    alike[level] = kept[pinOf(level)] != None ? kept[pinOf(level)] : bdd_->variable(pinOf(level));
            if (const Fn same = bdd_->compose(best, alike); same != False)
                best = same;
            picked = pickValues(best);
            for (const auto level : bdd_->support(bdd_->compose(some, picked)))
                if (variables_[level].kind == Kind::Input && picked[pinOf(level)] == None)
                    picked[pinOf(level)] = kept[pinOf(level)];
            for (uint32_t level = 0; level < variables_.size(); ++level)
                if (variables_[level].kind == Kind::Input && picked[pinOf(level)] == None)
                    picked[pinOf(level)] = picked[level];
            keepPins(state, others, last, picked);
            for (uint32_t level = 0; level < variables_.size(); ++level) {
                if (variables_[level].kind != Kind::Input || picked[level] != None)
                    continue;
                picked[level] = picked[atEdge(level)];
                // Drive the priming edges even when either value works.
                if (!order.empty() && picked[level] == None)
                    picked[level] = Fn(last[level] == True);
            }
            for (const auto level : bdd_->support(bdd_->compose(f, picked)))
                if (open[level] && (variables_[level].after || !others.contains(variables_[level].leaf)))
                    picked[level] = guess[level];
            return true;
        };
        for (size_t k = rings.size() - 1;; --k) {
            std::vector<Fn> packed;
            if (!delays.empty()) {
                packed = state;
                for (const auto& delay : delays)
                    delay.pack(packed);
            }
            const auto& current = delays.empty() ? state : packed;
            while (order.empty() && k > 0 && bdd_->compose(rings[k - 1], current) == True)
                --k;
            if (k == 0)
                break;
            size_t c = order.empty() ? 0 : order[order.size() - k];
            while (!pick(stepInto(rings[k - 1], current, searchSteps[c])))
                if (!order.empty() || ++c == steps_.size())
                    throw GiveUp{NoTrace};
            findMissed(steps_[c], others, state, picked);
            checkReads(others, state, c, picked);
            const auto next = follow(others, state, c, picked);
            const auto clock = clocks_[c];
            const auto dirty = levels_.at({Kind::Dirty});
            const bool late = next[dirty] == True && (state[dirty] != True || clock == to_);
            if (clock == to_) {
                previousClock = trace_.size() + 1;
                firstChange = 0;
            }
            if (late && !firstChange)
                firstChange = trace_.size() + 1;
            if (waveform_) {
                auto& wave = *waveform_;
                const auto& previous = wave.steps.empty() ? wave.initial : wave.steps.back().state;
                auto values = waveState(next, others, false);
                const bool changed = late || (values[0] != 'x' && previous[0] != 'x' && values[0] != previous[0]);
                if (clock == to_)
                    wave.change_step = 0;
                if (changed && !wave.change_step)
                    wave.change_step = trace_.size() + 1;
                record(clock, changed, std::move(values));
            }
            if (query_.collect_order || divider_)
                edge_order_ += clocks_[c] == from_ ? 'S' : clocks_[c] == to_ ? 'D' : '?';
            trace_.push_back(describeStep(clocks_[c], state, next, picked));
            state = next;
        }
        if (!pick(bdd_->compose(must_, state)))
            throw GiveUp{NoTrace};
        findMissed({withoutLate(must_, true)}, others, state, picked);
        checkReads(others, state, 1, picked);
        const auto finalValues = valuesOf(state, picked, unlisted(state, others, others));
        needed_.merge(startsBehind(withoutLate(must_, true), finalValues, picked, owed_));
        if (readsApart())
            findSplit(others, state, picked);
        auto out = Parts(*this, to_, state, picked).text();
        const auto [reader, identity] = witnessReader(finalValues);
        const bool control = reader && controlOnly(payload_[0], reader);
        const bool copy = identity && !control;
        late_dependency_ = copy ? ""
                                : (reader ? bitName(reader) : nameOf(capture_)) +
                                      (control ? " depends on control signal " : " depends on ") + bitName(payload_[0]);
        const auto event =
            copy ? nameOf(reader) + " captures " + bitName(payload_[0]) : "the next value of " + late_dependency_;
        window_ = std::make_shared<HoldCheck::CaptureWindow>(bitName(payload_[0]), reader ? bitName(reader) : "",
                                                             clockName(to_), copy, previousClock, firstChange, control);
        if (!previousClock)
            addPart(out, event + ", which changed before the first " + clockName(to_) + " edge in this trace");
        else
            addPart(out, event + ", which changed since the previous " + clockName(to_) + " edge");
        if (waveform_)
            record(to_, false, {});
        if (query_.collect_order || divider_)
            edge_order_ += 'D';
        trace_.push_back(clockName(to_) + " edge: " + out);
    }

    // The variable for the value of an input that a trace lists. A first stage on a pin has its own as well.
    uint32_t pinOf(uint32_t level) const { return variables_[level].by ? atEdge(level) : level; }

    // The same for the value after the edge, which an input keeps unless the step needs another.
    uint32_t atEdge(uint32_t level) const {
        const auto edge = levels_.find({Kind::Input, variables_[level].leaf});
        return edge != levels_.end() ? edge->second : level;
    }

    using Values = std::unordered_map<Bit, bool>;

    // Observe the chosen witness without spending any additional BDD effort.
    // A folded register can disappear from others when its next value is unknown.
    static char waveValue(Fn value) { return value == False ? '0' : value == True ? '1' : 'x'; }

    std::string waveState(const std::vector<Fn>& state, const Values& others, bool initial) const {
        std::string values(1, 'x');
        const Bit bit = payload_[0];
        if (const auto it = others.find(bit); it != others.end())
            values[0] = waveValue(it->second);
        for (uint32_t level = 0; level < variables_.size(); ++level) {
            const auto& v = variables_[level];
            if (v.kind != Kind::State)
                continue;
            if (v.leaf == bit) {
                values[0] = waveValue(state[level]);
                continue;
            }
            if (initial)
                waveform_->registers.push_back(bitName(v.leaf));
            values += waveValue(state[level]);
        }
        return values;
    }

    // A start value that neither a reset nor an initial value defines, or that a register settles to
    // while the reset lasts. By register, the ones that its current value depends on.
    struct Start {
        Bit leaf;
        bool value, settled;
        auto operator<=>(const Start&) const = default;
    };
    using Owed = std::unordered_map<Bit, std::set<Start>>;

    // The undefined start values that an outcome needs. `from` has the ones behind each value that it is
    // computed from, and `decided` tells whether the others are enough while those in a set are open.
    template <typename F> std::set<Start> startsFor(const std::map<uint32_t, std::set<Start>>& from, F&& decided) {
        std::set<Start> out;
        std::set<uint32_t> open;
        for (const bool listed : {false, true}) // rather the ones that the trace needs already
            for (const auto& [x, starts] : from)
                if (std::ranges::includes(needed_, starts) == listed) {
                    open.insert(x);
                    if (!decided(open)) {
                        open.erase(x);
                        out.insert(starts.begin(), starts.end());
                    }
                }
        return out;
    }

    // An input that a step does not need is 0, unless that sets or clears a register before the edge.
    void keepPins(const std::vector<Fn>& state, const Values& others, const std::vector<Fn>& last,
                  std::vector<Fn>& picked) {
        Moment before(*this, state, others, picked, false);
        for (const auto& [node, value] : before.values) {
            const Bit leaf = node << 1;
            if (!isRegister(leaf))
                continue;
            for (const Bit control : model_.clocking(leaf).controls) {
                if (!isLive(control) || before.valueOf(control) != true || before.valueOf(model_.next(leaf)) == value)
                    continue;
                for (const Bit x : leavesOf(control)) {
                    const auto edge = levels_.find({Kind::Input, x}), after = levels_.find({Kind::Input, x, 0, true});
                    if (edge != levels_.end() && picked[edge->second] == None)
                        picked[edge->second] = last[(after != levels_.end() ? after : edge)->second];
                }
            }
        }
    }

    // The registers that the steps depend on and that are not in the state, with their values at the start.
    Values startOfOthers(const std::vector<Fn>& state) {
        Values out;
        auto& all = followed_;
        all.clear();
        owed_.clear();
        std::unordered_set<Bit> seen;
        auto add = [&](Bit x) {
            if (isRegister(x) && canTrack(x) && !levels_.contains({Kind::State, x}) && seen.insert(x).second)
                all.push_back(x);
        };
        for (const auto& v : variables_)
            if (v.kind == Kind::Register)
                add(v.leaf);
        try {
            for (size_t i = 0; i < all.size(); ++i) {
                auto reads = model_.clocking(all[i]).controls;
                reads.push_back(model_.next(all[i]));
                for (const Bit read : reads)
                    for (const Bit x : std::vector<Bit>(leavesOf(read)))
                        add(x);
            }
            Settled values;
            if (!held_in_reset_.empty())
                settle(all, held_in_reset_, values);
            Moment begin(*this, state, {}, std::vector<Fn>(variables_.size(), None), false);
            for (const Bit x : all) {
                const auto it = values.known.find(x);
                const bool settled = it != values.known.end();
                out[x] = settled ? it->second : atPowerUp(x, true).value_or(false);
                for (const auto& [control, held] : fixedControls(x))
                    if (!settled && begin.valueOf(control) == true)
                        out[x] = held;
                if (held_in_reset_.empty() || !isReset(x))
                    owed_[x] = {{x, out[x], settled}};
            }
        } catch (const GiveUp&) {
            all.clear(); // too much work: none is followed
            out.clear();
            owed_.clear();
        }
        return out;
    }

    // The next state, with the values of the other registers after the step. One that
    // depends on something unknown is no longer followed.
    std::vector<Fn> follow(Values& others, const std::vector<Fn>& state, size_t c, std::vector<Fn>& picked) {
        auto moved = others;
        auto owed = owed_;
        const auto owe = [&](Bit leaf, std::set<Start> starts) {
            if (starts.empty())
                owed.erase(leaf);
            else
                owed[leaf] = std::move(starts);
        };
        const auto set = [&](Bit leaf, std::optional<bool> value, std::set<Start> starts) {
            if (value)
                moved[leaf] = *value;
            else
                moved.erase(leaf);
            owe(leaf, std::move(starts));
        };
        const auto oweTracked = [&] {
            const auto all = valuesOf(state, picked, unlisted(state, others, moved));
            for (uint32_t level = 0; level < variables_.size(); ++level)
                if (const auto& v = variables_[level]; v.kind == Kind::State)
                    owe(v.leaf, startsBehind(steps_[c][level], all, picked, owed));
        };
        const auto force = [&](Bit leaf, Moment& moment, const Owed& now) {
            for (const Bit control : model_.clocking(leaf).controls) {
                if (forced_off_.contains(control))
                    continue;
                const auto active = moment.valueOf(control);
                auto starts = moment.startsOf(control, now);
                if (active != false) {
                    starts.merge(moment.startsOf(model_.next(leaf), now));
                    set(leaf, active ? moment.valueOf(model_.next(leaf)) : active, std::move(starts));
                } else if (!starts.empty()) {
                    owed[leaf].merge(starts);
                }
            }
        };
        try {
            Moment before(*this, state, others, picked, false);
            for (const auto& [leaf, value] : before.overridden())
                before.values[leaf >> 1] = value;
            // Of these registers, the trace only names the payload as one that still reads an old value.
            Moment own = before;
            for (const auto& [reader, source, value] : missed_)
                if (reader == payload_[0])
                    own.values[source >> 1] = value;
            for (uint32_t level = 0; level < variables_.size(); ++level)
                if (const auto& v = variables_[level]; v.by == payload_[0] && !v.after && picked[level] != None)
                    own.values[v.leaf >> 1] = picked[level] == True;
            for (const Bit leaf : followed_)
                if (clockOf(leaf) == clocks_[c]) {
                    Moment& reads = leaf == payload_[0] ? own : before;
                    set(leaf, reads.valueOf(model_.next(leaf)), reads.startsOf(model_.next(leaf), owed_));
                } else if (changesWithPin(leaf))
                    force(leaf, before, owed_);
            oweTracked();
            Moment after(*this, advance(state, steps_[c], picked, unlisted(state, others, moved)), moved, picked, true);
            const auto now = owed;
            for (const Bit leaf : followed_)
                force(leaf, after, now);
        } catch (const GiveUp&) {
            moved.clear();
        }
        const auto rest = unlisted(state, others, moved);
        for (uint32_t level = 0; level < variables_.size(); ++level)
            if (const auto& v = variables_[level];
                v.kind == Kind::Register && v.after && moved.contains(v.leaf) && picked[level] == rest[level])
                picked[level] = None; // it has that value anyway
        const auto next = advance(state, steps_[c], picked, rest);
        const auto all = valuesOf(state, picked, rest);
        auto early = picked; // a first stage that samples the value after the edge shows that the input has it there
        for (uint32_t level = 0; level < variables_.size(); ++level)
            if (const auto& v = variables_[level]; v.kind == Kind::Input && v.by && picked[level] != None)
                if (const auto it = levels_.find({Kind::Input, v.leaf, 0, true});
                    it != levels_.end() && picked[it->second] == picked[level])
                    early[pinOf(level)] = picked[level];
        for (const Bit leaf : tracked_)
            if (const auto it = levels_.find({Kind::State, leaf}); it != levels_.end()) {
                const Fn now = next[it->second];
                if (now != bdd_->compose(stateAt(leaf, clocks_[c]), all)) { // an input can do that up to the next step
                    const bool later = changesWithPin(leaf) && !isHeldAt(leaf, now, next, moved, picked) &&
                                       !isHeldAt(leaf, now, next, moved, early);
                    changes_[leaf] = {ticks_.size() - !later, true};
                } else if (now != state[it->second])
                    changes_[leaf] = {ticks_.size() - 1, clockOf(leaf) != clocks_[c]};
            }
        // What the trace says about a register, it says about its value before the change as well.
        for (uint32_t level = 0; level < next.size(); ++level)
            if (const auto& v = variables_[level]; v.kind == Kind::State && next[level] != state[level])
                if (const auto it = owed_.find(v.leaf); it != owed_.end())
                    needed_.insert(it->second.begin(), it->second.end());
        oweTracked();
        // List what changes a register because it is 0, such as a clear pin that is active low, and the
        // registers whose value is not known.
        auto pins = all, open = all;
        for (uint32_t level = 0; level < all.size(); ++level)
            if (const auto& v = variables_[level]; v.kind == Kind::Input && picked[level] == None)
                pins[level] = None;
            else if (v.kind == Kind::Unknown ||
                     (v.kind == Kind::Register && !(v.after ? moved : others).contains(v.leaf)))
                open[level] = None;
        for (uint32_t level = 0; level < next.size(); ++level) {
            const auto& v = variables_[level];
            if (v.kind != Kind::State && v.kind != Kind::Dirty)
                continue;
            for (const auto x : bdd_->support(bdd_->compose(steps_[c][level], open)))
                if (variables_[x].kind == Kind::Unknown) // the next steps are for one of its values
                    doubt_ = "The transfer depends on " + partName(variables_[x].leaf) + ".";
                else if (v.kind == Kind::State)
                    picked[x] = all[x];
            if (next[level] == state[level])
                continue;
            needed_.merge(startsBehind(steps_[c][level], all, picked, owed));
            if (v.kind == Kind::State)
                for (const auto x : bdd_->support(bdd_->compose(steps_[c][level], pins))) {
                    auto other = all;
                    for (uint32_t y = 0; y < other.size(); ++y) // its value at the edge and the one after it
                        if (pins[y] == None && variables_[y].leaf == variables_[x].leaf)
                            other[y] = True;
                    if (bdd_->compose(steps_[c][level], other) != next[level])
                        picked[pinOf(x)] = False;
                }
        }
        others = std::move(moved);
        owed_ = std::move(owed);
        return next;
    }

    // The undefined start values that a function of a step needs, given all values in the step and what
    // the registers owe after it.
    std::set<Start> startsBehind(Fn f, std::vector<Fn> all, const std::vector<Fn>& picked, const Owed& after) {
        const auto known = all;
        for (uint32_t level = 0; level < all.size(); ++level)
            if (const auto& v = variables_[level];
                (v.after ? after : owed_).contains(v.leaf) &&
                (v.kind == Kind::State ||
                 (picked[level] == None && (v.kind == Kind::Register || v.kind == Kind::Choice))))
                all[level] = None;
        f = bdd_->compose(f, all);
        std::map<uint32_t, std::set<Start>> from;
        for (const auto level : bdd_->support(f))
            from[level] = (variables_[level].after ? after : owed_).at(variables_[level].leaf);
        return startsFor(from, [&](const std::set<uint32_t>& open) {
            auto values = known;
            for (const auto level : open)
                values[level] = None;
            return bdd_->compose(f, values) <= True;
        });
    }
    // Whether the inputs at the edge of a step hold a register at the value that it has after it.
    bool isHeldAt(Bit leaf, Fn value, const std::vector<Fn>& next, const Values& others,
                  const std::vector<Fn>& picked) {
        Moment edge(*this, next, others, picked, false);
        return edge.valueOf(model_.next(leaf)) == (value == True) &&
               std::ranges::any_of(model_.clocking(leaf).controls,
                                   [&](Bit x) { return isLive(x) && edge.valueOf(x) == true; });
    }
    bool changesWithPin(Bit leaf) {
        return std::ranges::any_of(model_.clocking(leaf).controls, [&](Bit c) {
            return isLive(c) && std::ranges::any_of(leavesOf(c), [&](Bit x) { return isInput(x) && !isFixed(x); });
        });
    }

    // Whether a register reads the value that another one had before it changed.
    bool readsOld(uint32_t level, const std::vector<Fn>& state, const std::vector<Fn>& picked, Bit clock) const {
        const auto& v = variables_[level];
        if (v.kind != Kind::Choice || picked[level] == None || state[levels_.at({Kind::Fresh, v.leaf, clock})] != True)
            return false;
        const auto now = overridden_.find(v.leaf);
        return picked[level] != (now != overridden_.end() ? Fn(now->second) : state[levels_.at({Kind::State, v.leaf})]);
    }

    // The search remembers that a register has changed, but not when. The RTL only repeats a
    // trace if every change that a register misses is close to its clock edge: no clock ticks twice
    // in between, nor from there to other such changes, and what has set or cleared the other
    // register without a clock still does.
    // Nor can a first stage sample a pulse of a pin that leaves alone what the pin sets or clears.
    // If not, solve() looks for a trace in which no register misses a change of the second kind.
    void checkReads(const Values& others, const std::vector<Fn>& state, size_t c, const std::vector<Fn>& picked) {
        ticks_.push_back(c);
        for (uint32_t level = 0; level < variables_.size(); ++level) {
            const auto& v = variables_[level];
            if (v.kind == Kind::Input && v.by && picked[level] != None) {
                const auto pin = pinOf(level);
                const auto it = levels_.find({Kind::Input, v.leaf, 0, true});
                if (picked[level] == picked[pin] || (it != levels_.end() && picked[level] == picked[it->second]))
                    continue;
                auto pulse = picked;
                pulse[pin] = picked[level];
                for (const auto& [leaf, value] : Moment(*this, state, others, pulse, false).overridden())
                    doubt_ = "The result depends on a pulse of " + bitName(v.leaf) + " that " + bitName(v.by) +
                             " samples and that " + bitName(leaf) + " misses.";
            }
            if (readsOld(level, state, picked, clocks_[c]))
                checkRead(v.by, v.leaf, others, state, picked);
        }
    }
    void checkRead(Bit reader, Bit leaf, const Values& others, const std::vector<Fn>& state,
                   const std::vector<Fn>& picked) {
        const auto change = changes_.find(leaf);
        bool close = change != changes_.end();
        // All reads whose steps overlap have to happen at about one time.
        size_t first = close ? change->second.step : ticks_.size();
        for (size_t i = first; i + 1 < ticks_.size(); ++i)
            joined_.insert(i);
        while (joined_.contains(first - 1))
            --first;
        std::set<size_t> seen;
        for (size_t i = first; i < ticks_.size(); ++i)
            close &= seen.insert(ticks_[i]).second;
        if (close && change->second.forced) {
            Moment now(*this, state, others, picked, false);
            close = std::ranges::any_of(model_.clocking(leaf).controls,
                                        [&](Bit x) { return isLive(x) && now.valueOf(x).value_or(true); });
        }
        if (!close)
            doubt_ = "The result depends on how long " + bitName(reader) + " can read the old value of " +
                     bitName(leaf) + ", which the search only approximates.";
    }

    // Whether the latch of a clock gate and the flop behind it both read the payload.
    bool readsApart() const {
        return std::ranges::any_of(variables_, [](const Variable& v) { return v.kind == Kind::Probe && v.by; });
    }

    // If the capture only depends on the payload when these two disagree, finds the one that still reads the
    // old value.
    void findSplit(const Values& others, const std::vector<Fn>& state, const std::vector<Fn>& picked) {
        const auto all = valuesOf(state, picked, unlisted(state, others, others));
        const auto capture =
            std::ranges::find_if(captures_, [&](const Capture& x) { return bdd_->compose(x.when, all) == True; });
        if (capture == captures_.end())
            return;
        const Bit bit = payload_[0];
        const auto moved = overridden_.find(bit);
        const Fn now = moved != overridden_.end() ? Fn(moved->second) : state[levels_.at({Kind::State, bit})];
        // Whether the rest of the readers decides what the register loads, by the values of the other variables.
        std::vector<Fn> old(variables_.size(), None);
        const auto decides = [&] {
            auto with = old, without = old;
            for (uint32_t level = 0; level < variables_.size(); ++level)
                if (variables_[level].kind == Kind::Probe && old[level] == None) {
                    with[level] = now;
                    without[level] = now ^ 1;
                }
            return bdd_->differ(bdd_->compose(capture->load, with), bdd_->compose(capture->load, without));
        };
        if (bdd_->compose(decides(), all) != True) {
            auto given = all;
            for (uint32_t level = 0; level < variables_.size(); ++level)
                if (variables_[level].kind == Kind::Probe)
                    given[level] = None;
            const Fn load = bdd_->compose(capture->load, given);
            const auto alike = std::vector<Fn>(variables_.size(), now);
            const auto reads = pickValues(load ^ (bdd_->compose(load, alike) == True));
            for (uint32_t level = 0; level < variables_.size(); ++level)
                if (const auto& v = variables_[level]; v.kind == Kind::Probe && reads[level] == (now ^ 1)) {
                    const Bit reader = v.by ? v.by : capture->reader;
                    old[level] = reads[level];
                    missed_.push_back({reader, bit, now == False});
                    if (moved == overridden_.end())
                        checkRead(reader, bit, others, state, picked);
                }
        }
        needed_.merge(startsBehind(decides(), all, picked, owed_));
    }

    // Whether a register samples another value of an input than the input has shortly before the edge.
    bool samplesApart(Bit leaf, const std::vector<Fn>& picked) const {
        for (uint32_t level = 0; level < variables_.size(); ++level)
            if (const auto& v = variables_[level];
                v.kind == Kind::Input && v.by == leaf && picked[level] != None && picked[level] != picked[pinOf(level)])
                return true;
        return false;
    }

    // An input that sets or clears a register at the edge of a step does so just before the edge. Finds
    // the registers that must read the old value there, for the outcomes in `step` to be what they are.
    void findMissed(const std::vector<Fn>& step, const Values& others, const std::vector<Fn>& state,
                    const std::vector<Fn>& picked) {
        missed_.clear();
        overridden_ = Moment(*this, state, others, picked, false).overridden();
        for (const auto& [leaf, value] : overridden_) {
            auto early = state;
            auto left = others;
            if (const auto at = levels_.find({Kind::State, leaf}); at != levels_.end())
                early[at->second] = Fn(value);
            else
                left[leaf] = value;
            const auto old = valuesOf(state, picked, unlisted(state, others, others));
            const auto now = valuesOf(early, picked, unlisted(early, left, others));
            auto old_at = old, now_at = now; // before what an input sets or clears after the edge
            for (uint32_t level = 0; level < variables_.size(); ++level)
                if (const auto& v = variables_[level]; v.kind == Kind::Input && v.after)
                    old_at[level] = now_at[level] = old[atEdge(level)];
            for (uint32_t level = 0; level < step.size(); ++level) {
                const auto& v = variables_[level];
                const bool last = step.size() == 1;
                const Bit reader = last ? captured_ : v.kind == Kind::Dirty ? payload_[0] : v.leaf;
                if (step[level] != None && (last || (v.kind != Kind::Fresh && reader != leaf)) &&
                    (bdd_->compose(step[level], old) != bdd_->compose(step[level], now) ||
                     bdd_->compose(step[level], old_at) != bdd_->compose(step[level], now_at)))
                    missed_.push_back({reader, leaf, !value});
                if (step[level] != None && !last && v.kind == Kind::State && reader == leaf &&
                    samplesApart(leaf, picked) && bdd_->compose(step[level], old) != bdd_->compose(step[level], now))
                    doubt_ = "The result depends on a pulse that " + bitName(leaf) + " misses.";
            }
        }
    }

    // What the design holds right before or after the edge of a step.
    struct Moment {
        Moment(Search& s, const std::vector<Fn>& state, const Values& others, const std::vector<Fn>& picked, bool after)
            : search(s) {
            for (const auto& [leaf, value] : others)
                values[leaf >> 1] = value;
            for (uint32_t level = 0; level < s.variables_.size(); ++level) {
                const auto& v = s.variables_[level];
                if (v.kind == Kind::State)
                    values[v.leaf >> 1] = state[level] == True;
                else if (v.kind == Kind::Input && s.pinOf(level) == level && picked[level] != None) {
                    if (v.after && after)
                        values[v.leaf >> 1] = picked[level] == True;
                    else if (!v.after)
                        values.try_emplace(v.leaf >> 1, picked[level] == True);
                }
            }
            for (const auto& [input, value] : s.running_)
                values[input >> 1] = value;
        }
        std::optional<bool> valueOf(Bit x) {
            for (const Bit leaf : search.leavesOf(x))
                if (search.isInput(leaf) && !search.isClock(leaf))
                    values.try_emplace(leaf >> 1, false);
            return search.constantOf(x, values, {});
        }
        // The registers that an active control gives another value than they have.
        std::map<Bit, bool> overridden() {
            std::map<Bit, bool> out;
            for (const auto& [node, held] : Held(values)) {
                if (!search.isRegister(node << 1))
                    continue;
                for (const Bit control : search.model_.clocking(node << 1).controls)
                    if (search.isLive(control) && valueOf(control) == true)
                        if (const auto value = valueOf(search.model_.next(node << 1)); value && *value != held)
                            out[node << 1] = *value;
            }
            return out;
        }
        // The undefined start values that this value needs, given what the registers owe.
        std::set<Start> startsOf(Bit x, const Owed& owed) {
            std::map<uint32_t, std::set<Start>> from;
            for (const Bit leaf : search.leavesOf(x))
                if (const auto it = owed.find(leaf); it != owed.end())
                    from[leaf] = it->second;
            if (from.empty() || !valueOf(x))
                return {};
            return search.startsFor(from, [&](const std::set<uint32_t>& open) {
                std::vector<Held::node_type> hidden;
                for (const Bit leaf : open)
                    hidden.push_back(values.extract(leaf >> 1));
                const bool same = search.constantOf(x, values, {}).has_value();
                for (auto& value : hidden)
                    values.insert(std::move(value));
                return same;
            });
        }
        Search& search;
        Held values;
    };

    // The values in a step of the variables that its description does not mention.
    std::vector<Fn> unlisted(const std::vector<Fn>& state, const Values& before, const Values& after) const {
        std::vector<Fn> out(variables_.size(), False);
        for (uint32_t level = 0; level < out.size(); ++level) {
            const auto& v = variables_[level];
            const auto& others = v.after ? after : before;
            if (v.kind == Kind::Choice)
                out[level] = state[levels_.at({Kind::State, v.leaf})];
            else if (const auto it = others.find(v.leaf); v.kind == Kind::Register && it != others.end())
                out[level] = Fn(it->second);
        }
        return out;
    }

    // A folded gate may have an inferred clock unrelated to the SGDC
    // declaration on its input. A witness must obey both constraints.
    bool timedClocks(Bit a, Bit b) {
        const auto& left = model_.clocking(a);
        const auto& right = model_.clocking(b);
        return query_.synchronous(*left.block, *right.block) ||
               (query_.timed_roots && isInput(left.edge) && isInput(right.edge) &&
                query_.timed_roots(*left.block, g_.leafOf(left.edge), *right.block, g_.leafOf(right.edge)));
    }

    // These clocks can pause between parent events. Replay only an
    // autonomous generator whose ticks cannot also advance the data cone.
    struct Divider {
        Bit edge;
        Held released;
        Values state;
        std::shared_ptr<HoldCheck::DividerReplay> evidence;
        Bit release_bit = 0;
        std::shared_ptr<HoldCheck::ClockReplay> blocked{};
        std::string reason{};
    };

    bool separateData(const Divider& divider, Bit parent) {
        Word queue;
        std::unordered_set<Bit> seen;
        auto include = [&](Bit pin) {
            if (pin >> 1 == parent >> 1 || divider.state.contains(pin))
                return false;
            if (isInput(pin))
                return true;
            if (!isRegister(pin))
                return false;
            if (seen.insert(pin).second)
                queue.push_back(pin);
            return queue.size() <= MaxDelayCone;
        };
        for (const Word* roots :
             std::array<const Word*, 6>{&query_.payload, &query_.capture, &word_, &capture_, &tracked_, &view_})
            if (!std::ranges::all_of(*roots, include))
                return false;
        for (const auto& v : variables_)
            if ((v.kind == Kind::State || v.kind == Kind::Register || v.kind == Kind::Input) && !include(v.leaf))
                return false;
        for (size_t i = 0; i < queue.size(); ++i) {
            const auto bit = queue[i];
            if (!canTrack(bit))
                return false;
            const auto info = model_.clocking(bit);
            if (!contains(clocks_, info.edge))
                return false;
            // Even an opposite-edge use of the parent or divider state
            // can decide whether a capture occurs. Include enables and
            // asynchronous controls as well as the sampled data.
            for (const auto root : {model_.ungated(bit), info.gate, info.runs})
                if (!std::ranges::all_of(leavesOf(root), include))
                    return false;
            for (const auto control : info.controls)
                if (!std::ranges::all_of(leavesOf(control), include))
                    return false;
        }
        return true;
    }

    std::string clockPath(Bit bit) const {
        const auto& leaf = g_.leafOf(bit);
        return leaf.symbol ? leaf.symbol->getHierarchicalPath() + BitModel::selectOf(*leaf.symbol, leaf.bit)
                           : bitName(bit);
    }

    const FFNode* registerOf(Bit bit) const {
        if (!isRegister(bit) || !query_.clock_driver)
            return nullptr;
        const auto& leaf = g_.leafOf(bit);
        return leaf.symbol ? query_.clock_driver(*leaf.symbol, leaf.bit) : nullptr;
    }

    // Collect direct controls only after the candidate is blocked. Limit
    // diagnostic work independently so it cannot turn into a search stop.
    void explainDriver(Bit edge, HoldCheck::ClockReplay& stop) {
        if (!isRegister(edge))
            return;
        const auto output = edge & ~Bit(1);
        std::unordered_set<Bit> seen{output};
        auto note = [&](Bit pin, const char* role, bool clock = false) {
            if (!isInput(pin) && !isRegister(pin)) {
                stop.driver_inputs_incomplete = true;
                return;
            }
            if (!seen.insert(pin & ~Bit(1)).second)
                return;
            if (stop.driver_inputs.size() >= 16) {
                stop.driver_inputs_incomplete = true;
                return;
            }
            auto& entry = stop.driver_inputs.emplace_back();
            entry.role = role;
            entry.signal = clockPath(pin);
            if (clock)
                entry.event = pin & 1 ? "negedge" : "posedge";
            if (const auto* ff = registerOf(pin)) {
                entry.reg = ff->hier_path;
                if (!clock && ff->domain && !ff->clock_path.empty()) {
                    entry.clock = ff->clock_path;
                    entry.event = edgeName(ff->domain->edge);
                }
            }
        };
        try {
            for (const auto clk : clocks_) {
                if (clk == NoClock || clk == from_ || clk == to_)
                    continue;
                note(clk, "other_clock", true);
                if (stop.blocker.empty() && !isInput(clk))
                    stop.blocker = "additional_clocks";
                const auto signal = isInput(clk) || isRegister(clk) ? clockPath(clk) : clockName(clk);
                doubt_ += " Replay also needs " + signal + " edges.";
            }
            if (!canTrack(output)) {
                stop.driver_inputs_incomplete = true;
                return;
            }
            const auto& driver = model_.clocking(output);
            note(driver.edge, "parent_clock", true);
            Effort work{MaxDelayCone, false};
            auto inputs = [&](Bit root, const char* role) {
                for (const auto id : coneOf({&root, 1}, work))
                    if (BitGraph::isLeaf(g_.node(id << 1)))
                        note(id << 1, role);
            };
            for (const auto control : driver.controls) {
                inputs(control, "async_control");
                if (stop.blocker.empty() && !isInput(control)) {
                    stop.blocker = "internal_control";
                    doubt_ += " Establish the divider's internal asynchronous control before replay.";
                }
            }
            inputs(driver.gate, "gate");
            inputs(driver.runs, "gate");
            inputs(model_.ungated(output), "next_state");
        } catch (const GiveUp&) {
            stop.driver_inputs_incomplete = true;
        } catch (const BitGraph::TooLarge&) {
            stop.driver_inputs_incomplete = true;
        }
    }

    std::optional<Divider> dividerOf(Bit edge, Bit user, HoldCheck::ClockReplay& stop) {
        if (query_.schedule || open_gate_ || !isRegister(edge) || (edge != from_ && edge != to_))
            return {};
        const auto output = edge & ~Bit(1);
        if (!canTrack(output))
            return {};
        const auto driver = model_.clocking(output);
        const auto parent = driver.edge;
        if (!isInput(parent) || isFixed(parent & ~Bit(1)) || driver.controls.size() != 1 ||
            running_nodes_.contains(parent >> 1))
            return {};
        // Inserting parent ticks must preserve the entire order, including
        // control flops clocked independently of the source and destination.
        for (const auto other : clocks_) {
            if (other == edge)
                continue;
            if (other == NoClock || !isInput(other))
                return {};
            if ((parent >> 1) == (other >> 1) || timedClocks(output, userOf(other))) {
                stop.blocker = "related_parent";
                doubt_ += " Parent " + clockPath(parent) + " cannot tick independently of " + clockPath(other) + ".";
                return {};
            }
        }
        if (isClock(parent))
            return {};
        const auto control = driver.controls.front();
        Bit reset = control;
        if (isRegister(control)) {
            const auto pin = control & ~Bit(1);
            if (pin == output || !canTrack(pin))
                return {};
            const auto& chain = model_.clocking(pin);
            if (chain.controls.size() != 1)
                return {};
            reset = chain.controls.front();
        }
        const auto off = bool(reset & 1);
        if (!isInput(reset) || !held_in_reset_.contains(reset >> 1) || held_in_reset_.at(reset >> 1) == off ||
            !running_.contains(reset & ~Bit(1)) || running_.at(reset & ~Bit(1)) != off)
            return {};

        Divider divider{edge, {{reset >> 1, off}}, {}, std::make_shared<HoldCheck::DividerReplay>()};
        Word bits{output};
        if (isRegister(control)) {
            divider.release_bit = control & ~Bit(1);
            bits.push_back(divider.release_bit);
            divider.evidence->release.emplace(clockPath(control), int(!(control & 1)));
        }
        for (size_t i = 0; i < bits.size(); ++i) {
            const auto bit = bits[i];
            if (!canTrack(bit) || running_nodes_.contains(bit >> 1))
                return {};
            const auto info = model_.clocking(bit);
            if (info.edge != parent || info.gate != BitGraph::True || !info.latches.empty() ||
                info.runs != BitGraph::True || info.controls.size() != 1)
                return {};
            const auto clear = info.controls.front();
            if (clear != control && clear != reset)
                return {};
            const auto d = model_.ungated(bit);
            // Each load must be fixed by its own asserted control alone.
            // The primary reset must in turn establish the internal one.
            const auto start = constantOf(d, {{clear >> 1, !(clear & 1)}}, {});
            if (!start)
                return {};
            divider.state.emplace(bit, *start);
            for (const auto pin : leavesOf(d)) {
                if (pin == (reset & ~Bit(1)))
                    continue;
                if (!isRegister(pin)) {
                    if (isInput(pin)) {
                        stop.blocker = "driver_input";
                        doubt_ += " The divider needs the value of " + clockPath(pin) + " at parent edges.";
                    }
                    return {};
                }
                if (!contains(bits, pin)) {
                    if (bits.size() == MaxTracked)
                        return {};
                    bits.push_back(pin);
                }
            }
        }
        if (const auto& release = divider.evidence->release;
            release && divider.state.at(divider.release_bit) != release->active)
            return {};
        if (divider.state.at(output) != bool(edge & 1) || !separateData(divider, parent))
            return {};
        auto& result = *divider.evidence;
        result.side = edge == from_ ? "source" : "destination";
        result.generated_clock = clockPath(edge);
        result.generated_event = edge & 1 ? "negedge" : "posedge";
        result.parent_clock = clockPath(parent);
        result.parent_event = parent & 1 ? "negedge" : "posedge";
        result.reset = clockPath(reset);
        result.reset_active = !off;
        result.state_bits = bits.size();
        result.folded_gates = model_.clocking(user).latches.size();
        return divider;
    }

    bool replayDivider(Divider& divider) {
        const auto output = divider.edge & ~Bit(1);
        const auto event = divider.edge == from_ ? 'S' : 'D';
        auto left = query_.max_depth;
        auto& state = divider.state;
        auto next = state;
        // Record the entire autonomous state, never just the output bit.
        // The two maps may visit their keys in different orders after a swap.
        Word order;
        for (const auto& [bit, _] : state)
            order.push_back(bit);
        using Key = std::bitset<MaxTracked>;
        std::unordered_map<Key, size_t> seen;
        auto repeat = [&]() -> std::optional<size_t> {
            Key key;
            for (size_t i = 0; i < order.size(); ++i)
                key[i] = state.at(order[i]);
            if (const auto it = seen.find(key); it != seen.end())
                return it->second;
            // Keep this diagnostic bounded even for a very deep search.
            if (seen.size() < 4096)
                seen.emplace(key, query_.max_depth - left);
            return {};
        };
        for (size_t step = 0; step < edge_order_.size(); ++step) {
            if (edge_order_[step] != event)
                continue;
            auto block = [&](const char* why, const std::string& message) {
                auto& stop = *divider.blocked;
                stop.blocker = why;
                stop.failed_step = step + 1;
                stop.parent_edges = query_.max_depth - left;
                divider.reason += " At candidate step " + std::to_string(step + 1) + ", after " +
                                  std::to_string(stop.parent_edges) + " parent edges, " + message;
                return false;
            };
            seen.clear();
            repeat();
            for (size_t count = 1;; ++count) {
                if (!left)
                    return block("parent_depth",
                                 "the parent edge limit was reached. Increase --data-hold-depth to retry.");
                --left;
                for (auto& [bit, value] : next) {
                    const auto loaded = constantOf(model_.ungated(bit), divider.released, state);
                    if (!loaded)
                        return false;
                    value = *loaded;
                }
                if (auto& release = divider.evidence->release) {
                    // All flops sampled the old reset. Its release reaches
                    // the divider after this edge. An assertion could instead
                    // trigger another load during the settling phase.
                    if (next.at(divider.release_bit) != release->active) {
                        if (!release->parent_edge)
                            release->parent_edge = query_.max_depth - left;
                    } else if (release->parent_edge) {
                        return block("control_reasserted", "the internal divider control asserted again.");
                    }
                }
                if (state == next)
                    return block("stationary_driver", "the divider state stopped changing. Check the clock driver.");
                state.swap(next);
                if (state.at(output) != next.at(output) && state.at(output) != bool(divider.edge & 1)) {
                    divider.evidence->ticks.push_back({step + 1, count});
                    break;
                }
                if (const auto start = repeat()) {
                    const auto period = query_.max_depth - left - *start;
                    const auto& evidence = *divider.evidence;
                    divider.blocked->cycle.emplace(*start, period, order.size(), evidence.reset, evidence.reset_active);
                    return block("cycle_without_edge", "the divider returned to its state at parent edge " +
                                                           std::to_string(*start) + " without the required " +
                                                           evidence.generated_event + ". The cycle lasts " +
                                                           std::to_string(period) + " parent edges after release of " +
                                                           evidence.reset + ". Check reset and mode assumptions.");
                }
            }
        }
        const auto& release = divider.evidence->release;
        return !divider.evidence->ticks.empty() && (!release || release->parent_edge);
    }

    // A free search can schedule two opposite edges independently. Retry
    // only a witness, never a proof, on a concrete legal order. Prime the
    // source and selector, sample once, then select, change and capture.
    bool replayOpposite(std::vector<Fn>& rings, std::span<const size_t> order) {
        if (clock_replay_->kind != "related_clocks" || query_.schedule || query_.max_depth <= order.size() ||
            open_gate_ || divider_ || clocks_.size() != 3 || clocks_[2] != (to_ ^ 1) || from_ >> 1 == to_ >> 1 ||
            !isInput(from_) || !isInput(to_) || word_.size() != 1 || capture_.size() != 1)
            return false;
        const Bit source = word_.front(), receiver = capture_.front(), selector = userOf(clocks_[2]);
        // Require the actual opposite RTL edges on one input, with no
        // folded gates, asynchronous controls or substituted clock aliases.
        for (Bit bit : {source, receiver, selector}) {
            const auto& clock = model_.clocking(bit);
            if (!isInput(clock.edge) || clock.edge != clockOf(bit) || clock.problem || clock.gate != BitGraph::True ||
                clock.runs != BitGraph::True || !clock.controls.empty() || !clock.latches.empty() ||
                !clock.event_symbol || clock.event_symbol != g_.leafOf(clock.edge).symbol ||
                clock.negative_event != bool(clock.edge & 1))
                return false;
        }
        for (Bit bit : {source, selector}) {
            const auto input = model_.ungated(bit) & ~Bit(1);
            if (!isInput(input) || isFixed(input) || isClock(input) || isNamed(input) || isTest(input))
                return false;
        }
        const auto& pins = leavesOf(model_.ungated(receiver));
        if (pins.size() != 2 || !contains(pins, source) || !contains(pins, selector))
            return false;

        // Each layer is an exact predecessor, without the shorter paths
        // retained by reach(). Reject a trace that needs a lucky power-up.
        std::vector<Fn> exact{project(withoutLate(must_, true), true)};
        for (const auto c : order | std::views::reverse) {
            const auto& step = steps_[c];
            const auto pre = bdd_->before(exact.back(), step, droppable(step, true), true);
            exact.push_back(project(withoutLate(pre, true), true));
            if (exact.back() == False)
                return false;
        }
        if (bdd_->both(start(false), exact.back() ^ 1) != False)
            return false;
        peak_rings_ = std::max(peak_rings_, exact.size());
        rings = std::move(exact);
        clock_replay_.reset();
        return true;
    }

    // Input clocks must be independent. A register clock must also
    // reproduce every effective tick, including the first one.
    void checkClocks(size_t rounds) {
        divider_.reset();
        if (open_gate_ && isClock(open_gate_->pin))
            throw GiveUp{NoTrace, true};
        using Replay = HoldCheck::ClockReplay;
        auto sample = [&](Bit user, Bit edge) -> Replay::SamplingClock {
            const auto& info = model_.clocking(user);
            const auto* symbol = g_.leafOf(user).symbol;
            auto effective = clockName(edge);
            if (BitGraph::isLeaf(g_.node(edge)) && !(edge & 1))
                effective += " rising";
            return {symbol ? symbol->getHierarchicalPath() : nameOf(user),
                    info.event_symbol ? info.event_symbol->getHierarchicalPath() : std::string{},
                    info.negative_event ? "negedge" : "posedge", std::move(effective)};
        };
        for (size_t i = 0; i < clocks_.size() && clocks_[i] != NoClock; ++i) {
            const Bit user = userOf(clocks_[i]);
            if (!isInput(clocks_[i])) {
                auto stop =
                    std::make_shared<Replay>("internal_clock", sample(user, clocks_[i]), rounds, tracked_.size());
                const auto& current = stop->sampling;
                doubt_ = "Cannot replay the data-hold candidate. The clock " +
                         (current.pin.empty() ? current.edge : current.pin) + " of " + current.reg +
                         " is generated or gated inside the design.";
                stop->folded_gates = model_.clocking(user).latches.size();
                if (const auto* ff = registerOf(clocks_[i])) {
                    stop->driver_register = ff->hier_path;
                    doubt_ += " The effective clock comes from " + ff->hier_path;
                    if (ff->domain && !ff->clock_path.empty()) {
                        stop->driver_clock = ff->clock_path;
                        stop->driver_event = edgeName(ff->domain->edge);
                        doubt_ += ", updated on " + stop->driver_event + " " + stop->driver_clock;
                    }
                    doubt_ += ".";
                }
                doubt_ += " Check its source and enable timing.";
                divider_ = dividerOf(clocks_[i], user, *stop);
                if (!divider_) {
                    explainDriver(clocks_[i], *stop);
                    clock_replay_ = std::move(stop);
                    return;
                }
                divider_->blocked = std::move(stop);
                divider_->reason = std::exchange(doubt_, {});
            }
            for (size_t j = 0; j < i; ++j) {
                const Bit other = userOf(clocks_[j]);
                if (clocks_[i] >> 1 != clocks_[j] >> 1 && !timedClocks(user, other))
                    continue;
                auto stop = std::make_shared<Replay>("related_clocks", sample(user, clocks_[i]), rounds,
                                                     tracked_.size(), sample(other, clocks_[j]));
                const auto& current = stop->sampling;
                doubt_ = "Cannot replay the data-hold candidate for " + current.reg +
                         (current.pin.empty() ? "" : " on " + current.pin) + ". The candidate assumes " +
                         stop->related.edge + " and " + current.edge +
                         " are unrelated, but they are not. Check the active edges and clock relationship.";
                clock_replay_ = std::move(stop);
                return;
            }
        }
    }
    // A register that runs on one of the clocks of the current round.
    Bit userOf(Bit clock) {
        for (const auto* word : {&word_, &capture_, &tracked_})
            for (const Bit bit : *word)
                if (clockOf(bit) == clock)
                    return bit;
        throw GiveUp{NoTrace, true};
    }

    static void addPart(std::string& out, const std::string& part) { out += (out.empty() ? "" : ", ") + part; }

    // The bits that a step reads and changes. Neighbours are written as one: "a[3:2]=01", "b[1:0] 01->10".
    class Parts {
    public:
        Parts(const Search& search, Bit clock, const std::vector<Fn>& state, const std::vector<Fn>& picked)
            : search_(search) {
            for (uint32_t level = 0; level < search.variables_.size(); ++level) {
                const auto v = search.variables_[level];
                if (picked[level] == None)
                    continue;
                const auto pin = v.kind == Kind::Input ? search.atEdge(level) : level;
                if (clock == NoClock) {
                    if (v.after)
                        add("", v.leaf, picked[level]);
                    continue;
                }
                if (v.kind == Kind::Input && (level == pin || (picked[level] == True) != (picked[pin] == True)))
                    add(v.after        ? "then "
                        : level != pin ? search.bitName(v.by) + " samples "
                                       : "",
                        v.leaf, picked[level]);
                if (search.readsOld(level, state, picked, clock))
                    add(search.bitName(v.by) + " still reads ", v.leaf, picked[level]);
                if (v.kind == Kind::Register && !contains(search.payload_, v.leaf)) // "changes" says that already
                    add("if ", v.leaf, picked[level]);
            }
            for (const auto& [reader, source, value] : search.missed_)
                add(search.bitName(reader) + " still reads ", source, Fn(value));
        }

        void add(const std::string& lead, Bit leaf, Fn after, Fn before = None) {
            const auto name = search_.bitName(leaf);
            const auto at = name.ends_with(']') ? name.rfind('[') : name.size();
            bits_[{before != None ? 2 : lead == "then ", lead + name.substr(0, at)}][search_.g_.leafOf(leaf).bit] = {
                name.substr(at), before, after};
        }

        std::string text() const {
            std::string out;
            for (const auto& [part, bits] : bits_)
                for (auto it = bits.begin(); it != bits.end();) {
                    auto select = it->second.select;
                    std::string before, after;
                    for (auto last = it; it != bits.end() && it->first + 1 >= last->first; last = it++) {
                        if (it != last)
                            select = select.substr(0, select.find_first_of(":]")) + ":" + it->second.select.substr(1);
                        before += std::to_string(it->second.before);
                        after += std::to_string(it->second.after);
                    }
                    addPart(out, part.second + select + (part.first == 2 ? " " + before + "->" + after : "=" + after));
                }
            return out;
        }

    private:
        struct Value {
            std::string select;
            Fn before, after;
        };
        const Search& search_;
        // At the edge, after it or a change, and by name: the bits from the left one to the right one.
        std::map<std::pair<int, std::string>, std::map<uint32_t, Value, std::greater<>>> bits_;
    };

    std::string describeStep(Bit clock, const std::vector<Fn>& before, const std::vector<Fn>& after,
                             const std::vector<Fn>& picked) {
        Parts parts(*this, clock, before, picked);
        for (uint32_t level = 0; level < variables_.size(); ++level)
            if (const auto v = variables_[level]; v.kind == Kind::State && before[level] != after[level])
                parts.add("", v.leaf, after[level], before[level]);
        auto out = parts.text();
        const auto dirty = levels_.at({Kind::Dirty});
        if (after[dirty] == True && !isTracked(payload_[0]) && (before[dirty] != True || clock == to_))
            addPart(out, bitName(payload_[0]) + " changes");
        return (clock == NoClock ? "between edges" : clockName(clock) + " edge") + ": " +
               (out.empty() ? "no change" : out);
    }

    BitModel& model_;
    const BitGraph& g_;
    const HoldQuery& query_;
    HoldInputs& inputs_;
    Effort effort_;
    const char* phase_ = "connectivity";
    size_t peak_rings_ = 0;

    // The transfer that is being decided, and the bits of it that the current search is about.
    Word word_, capture_;
    Word payload_, readers_;
    Bit from_ = 0, to_ = 0;
    std::optional<OpenGate> open_gate_;
    std::map<Bit, Bit> same_clock_;     // by clock edge: the one that stands for it
    std::vector<Bit> clock_users_;      // a register for each input clock that stands for itself
    std::vector<Transfer> transfers_;   // the query itself, then the others that the proof relies on
    std::set<Bit> others_read_;         // by the capture of the query, of other clocks
    std::set<Bit> early_;               // read by it as well, after fewer stages than required
    std::map<Bit, std::string> unsafe_; // why a flop that copies another clock is no synchronizer
    bool allow_delay_ = true, tried_delay_ = false;
    bool nested_ = false;               // deciding one of the others
    bool in_time_ = false;              // looking for a trace that does not need a late change to be missed

    // The registers followed exactly, in the order they were added.
    Word tracked_;
    std::unordered_set<Bit> tracked_set_;
    Word view_; // the registers that readResets() looks at

    std::vector<uint32_t> cone_;
    slang::flat_hash_map<uint32_t, uint32_t> place_;
    std::unordered_map<uint32_t, Fanin> leaves_;
    std::unordered_map<Bit, Sources> sources_;
    std::unordered_map<Bit, std::optional<Word>> pins_;
    std::unordered_map<const Word*, Bit> alike_;   // by what an Opaque leaf reads, the first such leaf
    std::unordered_map<Bit, bool> late_, settled_; // changesLate() and isSettled() in the current round

    // Resets, as functions of the leaves that the asynchronous controls read.
    Bdd resets_{effort_, query_.bdd_nodes};
    std::vector<Bit> reset_leaves_;
    std::map<Bit, uint32_t> reset_levels_;
    std::unordered_set<Bit> forced_off_;
    std::map<Bit, bool> running_;     // resets, with their value while the design runs
    std::unordered_set<Bit> by_name_; // of these, the synchronous ones
    std::set<Bit> selects_;           // inputs that select a reset, and keep an unknown value
    std::vector<Bit> other_controls_; // of registers that are read and not tracked, by a reset with a name
    bool again_ = false;              // one has been added
    Held held_in_reset_;
    Held internal_reset_active_;
    Held internal_reset_inactive_;
    std::unordered_map<uint32_t, size_t> internal_reset_index_;
    Held case_nodes_;
    std::unordered_map<uint32_t, size_t> case_node_index_;
    Held running_nodes_;
    std::set<size_t> used_internal_resets_;
    std::set<size_t> used_case_nodes_;
    std::vector<std::string> quasi_static_assumed_;
    Settled starts_;
    Word dependent_bits_;
    std::optional<Fanout> fanout_;
    std::vector<LaneFanout> lane_fanouts_;
    bool early_reset_ = false;
    bool start_dependent_ = false;
    bool follow_reset_ = false;
    std::unordered_map<Bit, Convergence> converged_;
    std::map<Bit, size_t> reset_edges_;

    // The functions of the current round.
    std::optional<Bdd> bdd_;
    std::vector<Variable> variables_; // by level
    std::map<Variable, uint32_t> levels_;
    std::unordered_map<Bit, std::unordered_map<uint32_t, Fn>> shared_;
    std::unordered_map<Bit, Fn> loads_;
    std::vector<Bit> loaded_;
    std::optional<std::set<std::pair<Bit, Bit>>> logic_pins_; // with the clock of the logic, see passesLogic()
    std::map<std::pair<Bit, Bit>, Fn> after_;
    std::vector<Bit> clocks_;
    std::vector<std::vector<Fn>> steps_; // by clock and level: the next value of a state variable
    std::vector<Capture> captures_;
    Fn source_turn_ = True, dest_turn_ = True;
    Fn may_capture_ = False, must_capture_ = False, may_ = False, must_ = False;
    Fn delay_domain_ = True;

    // What the result is worded with.
    std::shared_ptr<HoldWaveform> waveform_;
    Bit captured_ = 0, hidden_ = 0;
    bool no_condition_ = false, initial_values_ = false;
    std::vector<std::string> resets_off_, named_resets_, unnamed_resets_, opposite_resets_, settling_, kept_,
        start_names_, trace_;
    std::string edge_order_, late_dependency_;
    std::shared_ptr<const HoldCheck::CaptureWindow> window_;
    std::shared_ptr<const HoldCheck::ClockReplay> clock_replay_;
    std::optional<Divider> divider_;
    bool opposite_replay_ = false;
    std::array<std::vector<std::string>, 4> chosen_; // registers that start at 0 and 1, inputs that stay there
    std::map<std::string, Word> unsettled_;          // bits by their variable, or other logic
    std::set<std::string> local_inputs_;
    bool guarded_copies_ = true, unreachable_capture_ = false;
    std::string unused_, doubt_;

    // Of the trace that is being written: the registers that are followed although they are not tracked,
    // the undefined start values that the registers now depend on and that the trace needs, the clock of
    // each step, and when each register changed.
    struct Change {
        size_t step; // the first one that can be close to the change
        bool forced; // without a clock edge
    };
    Word followed_;
    Owed owed_;
    std::set<Start> needed_;
    std::vector<size_t> ticks_;
    std::set<size_t> joined_; // steps that a read of an old value holds together with the next one
    std::unordered_map<Bit, Change> changes_;
    std::map<Bit, bool> overridden_;                 // by an input before the edge of this step, with the new values
    std::vector<std::tuple<Bit, Bit, bool>> missed_; // of these: reader, register and old value
};

} // namespace

std::vector<HoldCheck::CopyLane> captureCopies(BitModel& model, const HoldQuery& query) {
    constexpr size_t MaxReaders = 256;
    if (query.payload.empty() || query.payload.size() > MaxResetProbe || query.capture.size() > MaxReaders)
        return {};
    HoldInputs inputs;
    HoldQuery probe;
    probe.effort = std::min(query.effort, MaxResetProbe);
    probe.payload = query.payload;
    probe.capture = query.capture;
    try {
        return Search(model, probe, inputs).captureCopies();
    } catch (const GiveUp&) {
        return {};
    } catch (const BitGraph::TooLarge&) {
        return {};
    }
}

HoldResult searchHold(BitModel& model, const HoldQuery& query, HoldInputs& inputs) {
    return Search::check(model, query, inputs);
}

std::optional<HoldCheck> inactiveRequest(BitModel& model, const HoldQuery& query, Bit request) {
    HoldInputs inputs;
    try {
        return Search(model, query, inputs).inactiveRequest(request);
    } catch (const GiveUp&) {
        return {};
    }
}

std::optional<HoldCheck> sourceInvariant(BitModel& model, const HoldQuery& query, HoldInputs& inputs,
                                         HoldCheck* failure) {
    try {
        Search probe(model, query, inputs);
        if (auto retained = probe.sourceInvariant())
            return retained;
        if (auto held = probe.heldReset())
            return held;
        if (auto retained = probe.resetProofs())
            return retained;
    } catch (const GiveUp&) {
        // A common reset may avoid exploring a large unconstrained cone.
    }
    if (!query.declared_resets.empty()) {
        try {
            if (auto retained = Search(model, query, inputs).derivedReset())
                return retained;
        } catch (const GiveUp&) {
            // A receiver may use only a small part of the sender.
        }
    }
    try {
        Search probe(model, query, inputs);
        if (auto selected = query.payload.size() == 1 ? probe.settledInvariant() : probe.selectedInvariant())
            return selected;
    } catch (const GiveUp&) {
        // The sender proof can proceed without the entire receiver model.
    }
    try {
        if (auto proof = Search(model, query, inputs).controllerInvariant())
            return proof;
    } catch (const GiveUp&) {
        // A wider, independently clocked controller can still have a sticky output.
    }
    if (query.payload.size() != 1 || query.capture.empty() || query.declared_resets.empty() || query.sync_stages > 2)
        return {};
    Search completion(model, query, inputs);
    try {
        return completion.completionInvariant();
    } catch (const GiveUp& e) {
        if (failure && !failure->step_limit && e.requested) {
            failure->step_limit = std::make_shared<HoldCheck::StepLimit>("completion", query.effort, completion.spent(),
                                                                         e.requested, 0, std::nullopt, query.max_steps);
            failure->reason += " The completion proof also ran out of steps.";
        }
        return {};
    }
}

std::optional<HoldCheck> receiverInvariant(BitModel& model, const HoldQuery& query, HoldInputs& inputs) {
    try {
        HoldQuery reversed = query;
        std::swap(reversed.payload, reversed.capture);
        if (auto check = Search(model, reversed, inputs).receiverInvariant())
            return check;
    } catch (const GiveUp&) {
        // Data dependence can be much smaller than a full receiver proof.
    }
    // The sender may have exhausted its search before reaching the
    // receiver's small reset-stable guard. Check it with a fresh cone.
    if (!query.declared_resets.empty()) {
        try {
            if (auto guard = Search(model, query, inputs).resetMasked())
                return guard;
        } catch (const GiveUp&) {
            // Explicit mode levels can still isolate the receiver.
        }
    }
    if (query.case_assumptions.empty())
        return {};
    try {
        return Search(model, query, inputs).modeMasked();
    } catch (const GiveUp&) {
        return {};
    }
}

} // namespace sv_cdccheck
