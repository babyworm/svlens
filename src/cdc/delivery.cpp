#include "delivery.h"
#include "hold_search.h"
#include "sgdc_signal.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <map>
#include <unordered_map>

namespace sv_cdccheck {
namespace {

using Property = DeliveryCheck::Property;

struct Unsupported {
    std::string reason;
    std::string signal = {}, other = {};
};

// A transaction monitor over the actual FF equations. Inputs may change at
// every event. An edge samples the handshake before updating the registers.
class DeliverySearch {
    using Kind = BitGraph::Kind;
    using Functions = std::vector<Fn>;
    slang::ast::Compilation& compilation_;
    const ClockDatabase& clocks_;
    BitModel& model_;
    DeliveryCheck& report_;
    size_t depth_;
    Effort effort_;
    Bdd bdd_;
    Bit source_, dest_, reset_;
    std::map<Bit, bool> fixed_, resets_;
    std::map<Bit, Fn> functions_;
    std::map<std::string, Fn> inputs_;
    Word registers_;
    Functions next_, expected_, sent_, received_;
    std::vector<bool> inputsToDrop_;
    Fn start_ = True, sourceTurn_, destTurn_, resetLevel_, pending_, accept_, take_, bad_, waiting_;
    Fn ready_ = False, offer_ = False;

    bool returning() const { return report_.property == Property::Return; }
    bool sourceCheck() const { return !report_.source_offer.empty(); }

    Fn variable(bool input = false) {
        if (next_.size() >= 2048)
            throw GiveUp{"The delivery cone exceeds 2048 symbolic variables."};
        const Fn var = bdd_.variable(static_cast<uint32_t>(next_.size()));
        inputsToDrop_.push_back(input);
        next_.push_back(None);
        return var;
    }

    Word resolve(const std::string& path) {
        auto signal = sgdc_detail::resolveSignalBits(model_, compilation_, path);
        if (signal.bits.empty())
            throw Unsupported{"Cannot resolve delivery signal " + path + ".", path};
        return std::move(signal.bits);
    }

    Bit scalar(const std::string& path, bool input = false) {
        const auto w = resolve(path);
        if (w.size() != 1)
            throw Unsupported{"Expected a scalar signal at " + path + ".", path};
        const Bit b = w.front();
        if (input && ((b & 1) || model_.graph.node(b).kind != Kind::Input || inputName(b) != path))
            throw Unsupported{"Expected a primary input at " + path + ".", path};
        return b;
    }

    std::string inputName(Bit b) const {
        const auto& leaf = model_.graph.leafOf(b);
        if (!leaf.symbol)
            throw Unsupported{"A delivery input has no RTL symbol."};
        return leaf.symbol->getHierarchicalPath() + BitModel::selectOf(*leaf.symbol, leaf.bit);
    }

    Fn function(Bit bit, unsigned depth = 0) {
        if (BitGraph::isConstant(bit))
            return bit;
        if (bit & 1)
            return function(bit ^ 1, depth) ^ 1;
        if (const auto it = functions_.find(bit); it != functions_.end())
            return it->second;
        if (depth >= 1024)
            throw GiveUp{"The delivery logic exceeds 1024 levels."};
        const auto node = model_.graph.node(bit);
        const auto eval = [&](Bit op) { return function(op, depth + 1); };
        Fn value;
        switch (node.kind) {
        case Kind::Input:
            if (bit == source_ || bit == dest_)
                throw Unsupported{"A clock is used as data in the delivery cone."};
            if (const auto it = resets_.find(bit); it != resets_.end()) {
                value = resetLevel_ ^ Fn(it->second != report_.reset_active);
                inputs_.emplace(inputName(bit), Fn(!it->second));
                break;
            }
            if (const auto it = fixed_.find(bit); it != fixed_.end())
                value = it->second;
            else
                value = variable(true);
            inputs_.emplace(inputName(bit), value);
            break;
        case Kind::Register:
            value = variable();
            registers_.push_back(bit);
            break;
        case Kind::And:
            value = bdd_.both(eval(node.a), eval(node.b));
            break;
        case Kind::Xor:
            value = bdd_.differ(eval(node.a), eval(node.b));
            break;
        case Kind::Mux:
            value = bdd_.ite(eval(node.a), eval(node.b), eval(node.c));
            break;
        default:
            throw Unsupported{"Opaque or incomplete logic in the delivery cone."};
        }
        functions_.emplace(bit, value);
        return value;
    }

    Fn withReset(Fn f, bool active) { return bdd_.compose(f, {Fn(active == report_.reset_active)}); }

    Fn sourceSample(const std::string& path) {
        const Bit pin = scalar(path);
        const Bit root = pin & ~Bit(1);
        if (resets_.contains(root) || root == source_ || root == dest_)
            throw Unsupported{"Source handshake signal " + path + " must be distinct from clocks and resets.", path};
        return bdd_.both(sourceTurn_, withReset(function(pin), false));
    }

    const ClockSource* primary(const std::string& path) const {
        const auto it = clocks_.root_by_path.find(path);
        if (it == clocks_.root_by_path.end())
            return nullptr;
        const auto* c = it->second;
        if (!c || c->master || c->is_unsafe_comb_clock || c->type != ClockSource::Type::Primary ||
            c->declaration == ClockSource::Declaration::Inferred)
            return nullptr;
        return c;
    }

    void clockSteps() {
        if (report_.clock_model == "free") {
            sourceTurn_ = variable(true);
            destTurn_ = sourceTurn_ ^ 1;
            report_.assumptions.emplace_back("Either clock can have the next rising edge.");
            return;
        }
        const auto* s = primary(report_.source_clock);
        const auto* d = primary(report_.dest_clock);
        if (!s || !d || s == d || !s->period_ns || !d->period_ns)
            throw Unsupported{"Periodic delivery requires periods for two declared primary clocks."};
        report_.source_period_ns = s->period_ns;
        report_.dest_period_ns = d->period_ns;
        const auto schedule = holdSchedule(*s->period_ns, *d->period_ns);
        if (!schedule)
            throw Unsupported{"Periods must resolve to integer fs and at most 16384 edges per cycle."};
        Functions phase, src, dst;
        for (unsigned i = 0; i < std::bit_width(schedule->size()); ++i)
            phase.push_back(variable());
        std::tie(sourceTurn_, destTurn_) = scheduleSteps(bdd_, *schedule, phase, src, dst);
        for (size_t i = 0; i < phase.size(); ++i)
            next_[bdd_.level(phase[i])] = bdd_.ite(sourceTurn_, src[i], dst[i]);
        start_ = bdd_.either(sourceTurn_, destTurn_);
        report_.assumptions.emplace_back(
            "Both clocks run continuously at the declared periods with arbitrary initial phase.");
    }

    void registerSteps() {
        // Reading a D input may discover more registers. Close the cone
        // before searching so no unmodeled FF can become a free input.
        for (size_t i = 0; i < registers_.size(); ++i) {
            const Bit b = registers_[i];
            const auto& c = model_.clocking(b);
            if (c.problem || c.gate != BitGraph::True || c.runs != BitGraph::True || !c.latches.empty() ||
                (c.edge != source_ && c.edge != dest_) || model_.startsLate(b))
                throw Unsupported{"Delivery requires two ungated rising-edge clocks and unique FF drivers."};
            for (const auto control : c.controls) {
                const auto it = resets_.find(control & ~Bit(1));
                if (it == resets_.end() || it->second != !(control & 1))
                    throw Unsupported{"The transfer has another asynchronous control."};
            }
            const Fn turn = c.edge == source_ ? sourceTurn_ : destTurn_;
            const Fn update = function(model_.next(b));
            const Fn initial = withReset(update, true);
            if (initial != False && initial != True)
                throw Unsupported{"Reset must determine every tracked FF on the common reset edge."};
            const Fn var = function(b);
            start_ = bdd_.both(start_, var ^ (initial ^ 1));
            next_[bdd_.level(var)] = bdd_.ite(turn, withReset(update, false), var);
        }
    }

    // Saturate at the threshold. A long pause on the other clock must
    // neither wrap an age nor count the acceptance edge toward its budget.
    Fn edgeCount(Fn counting, Fn turn, uint32_t limit) {
        Functions bits;
        Fn full = True;
        for (unsigned i = 0; i < std::bit_width(limit); ++i) {
            const auto bit = variable();
            bits.push_back(bit);
            start_ = bdd_.both(start_, bit ^ 1);
            full = bdd_.both(full, (limit >> i) & 1 ? bit : bit ^ 1);
        }
        Fn carry = bdd_.both(turn, full ^ 1);
        for (Fn bit : bits) {
            next_[bdd_.level(bit)] = bdd_.both(counting, bdd_.differ(bit, carry));
            carry = bdd_.both(bit, carry);
        }
        return full;
    }

    Fn build(const std::string& sent, const std::string& received, bool unbounded = false) {
        source_ = scalar(report_.source_clock, true);
        dest_ = scalar(report_.dest_clock, true);
        reset_ = scalar(report_.reset, true);
        if (source_ == dest_ || source_ == reset_ || dest_ == reset_)
            throw Unsupported{"The two clocks and reset must be distinct inputs.",
                              source_ == dest_ ? report_.source_clock : report_.reset,
                              source_ == reset_ ? report_.source_clock : report_.dest_clock};
        // Resolve aliases in the original graph. In particular, a second
        // reset must not be allowed to pulse between two active transfers.
        resets_.emplace(reset_, report_.reset_active);
        for (const auto& [name, high] : clocks_.sgdc_resets) {
            const Bit bit = scalar(name);
            const Bit root = bit & ~Bit(1);
            if (model_.graph.node(root).kind != Kind::Input || root == source_ || root == dest_)
                throw Unsupported{"A declared reset does not resolve to a primary reset input: " + name};
            const bool active = high != bool(bit & 1);
            auto [it, added] = resets_.emplace(root, active);
            if (it->second != active)
                throw Unsupported{"The delivery reset polarity conflicts with SGDC at " + name + "."};
            if (added)
                report_.assumptions.push_back(inputName(root) + " is asserted at " + (active ? "1" : "0") +
                                              " during reset only.");
        }
        for (const auto& [name, high] : clocks_.clock_case_analysis) {
            const auto b = scalar(name, true);
            if (resets_.contains(b) || b == source_ || b == dest_)
                throw Unsupported{"A delivery clock or reset is tied by case analysis."};
            fixed_.emplace(b, high);
            report_.assumptions.push_back(name + " = " + (high ? "1" : "0"));
        }
        resetLevel_ = variable(true); // level zero for withReset()
        clockSteps();
        report_.assumptions.emplace_back(
            "One common reset edge precedes operation. No later resets, coincident edges, jitter or metastability.");
        pending_ = variable();
        start_ = bdd_.both(start_, pending_ ^ 1);
        accept_ = bdd_.both(sourceTurn_, withReset(function(scalar(report_.accept)), false));
        take_ = bdd_.both(destTurn_, withReset(function(scalar(report_.take)), false));
        Fn remember = accept_;
        Fn waiting = bdd_.both(pending_, take_ ^ 1);
        Fn traffic = False;
        if (returning() || sourceCheck())
            ready_ = sourceSample(report_.return_ready);
        if (sourceCheck()) {
            // Track actual acceptance, even when the advertised handshake
            // disagrees. Receiver permission never frees the single slot.
            offer_ = sourceSample(report_.source_offer);
            if (report_.property == Property::Ready) {
                bad_ = bdd_.both(pending_, ready_);
                traffic = accept_;
                report_.assumptions.emplace_back("One slot. Only a destination take frees an accepted word.");
            } else {
                traffic = bdd_.both(ready_, offer_);
                bad_ = bdd_.differ(accept_, traffic);
                report_.assumptions.emplace_back("Acceptance must equal ready AND offer on every source edge.");
            }
        } else if (returning()) {
            // Another take cannot clear a pending return. Permission may drop
            // as soon as the destination consumes the original word.
            remember = take_;
            waiting = bdd_.both(pending_, ready_ ^ 1);
            waiting_ = bdd_.both(waiting, bdd_.either(sourceTurn_, destTurn_));
            traffic = bdd_.both(pending_, ready_);
            report_.assumptions.emplace_back(
                "Both clocks keep advancing. No continued permission or new offer is assumed after a take.");
        } else if (report_.progress_allow.empty()) {
            report_.assumptions.emplace_back("One outstanding offer. Eventual consumption is not checked.");
        } else {
            const auto pin = scalar(report_.progress_allow, true);
            if (resets_.contains(pin) || pin == source_ || pin == dest_)
                throw Unsupported{"Progress permission must be a primary input distinct from clocks and resets.",
                                  report_.progress_allow};
            const Fn allow = function(pin);
            // Track the oldest continuously permitted offer. Another accept
            // cannot postpone its deadline. Dropping permission cancels it.
            remember = bdd_.both(allow, bdd_.both(accept_, pending_ ^ 1));
            waiting = bdd_.both(waiting, allow);
            if (unbounded) {
                waiting_ = bdd_.both(waiting, bdd_.either(sourceTurn_, destTurn_));
            } else {
                const Fn src = edgeCount(waiting, sourceTurn_, report_.progress_source_edges);
                const Fn dst = edgeCount(waiting, destTurn_, report_.progress_dest_edges - 1);
                bad_ = bdd_.both(bdd_.both(waiting, destTurn_), bdd_.both(src, dst));
            }
            traffic = bdd_.both(allow, bdd_.both(pending_, take_));
            report_.assumptions.push_back(
                report_.progress_allow +
                " must stay high from acceptance through every subsequent edge for this deadline to apply.");
            report_.assumptions.push_back("Take is due by the first destination edge with at least " +
                                          std::to_string(report_.progress_source_edges) + " source and " +
                                          std::to_string(report_.progress_dest_edges) +
                                          " destination edges since acceptance, including that edge.");
        }
        next_[bdd_.level(pending_)] = bdd_.either(remember, waiting);

        const auto data = resolve(sent), rx = resolve(received);
        if (data.size() != rx.size())
            throw Unsupported{"Sent and received widths differ.", sent, received};
        for (size_t i = 0; i < data.size(); ++i) {
            if ((rx[i] & 1) || model_.graph.node(rx[i]).kind != Kind::Register || model_.clocking(rx[i]).edge != dest_)
                throw Unsupported{"The received value must be the Q output of a destination register.", received};
            sent_.push_back(withReset(function(data[i]), false));
            function(rx[i]);
            if (returning())
                continue;
            const Fn bit = variable();
            expected_.push_back(bit);
            next_[bdd_.level(bit)] = bdd_.ite(remember, sent_.back(), bit);
        }
        registerSteps();
        Fn different = False;
        for (size_t i = 0; i < rx.size(); ++i) {
            const Fn value = next_[bdd_.level(function(rx[i]))];
            received_.push_back(value);
            if (report_.property == Property::Delivery)
                different = bdd_.either(different, bdd_.differ(expected_[i], value));
        }
        if (report_.property != Property::Delivery)
            return traffic;
        const Fn overwrite = bdd_.both(accept_, pending_);
        const Fn wrong = bdd_.both(take_, bdd_.either(pending_ ^ 1, different));
        bad_ = bdd_.either(overwrite, wrong);
        return bdd_.both(take_, bdd_.both(pending_, different ^ 1));
    }

    enum class Goal { FromReset, Closure };

    // A guard constrains the prefix, never the final event. Liveness
    // requires the entire closure even if reset has already been reached.
    Functions reach(Fn event, Fn guard = None, Goal goal = Goal::FromReset) {
        Functions rings{bdd_.exists(event, inputsToDrop_)};
        const Fn valid = guard == None ? bdd_.either(sourceTurn_, destTurn_) : guard;
        while (goal == Goal::Closure || bdd_.both(start_, rings.back()) == False) {
            if (rings.back() == False)
                break;
            if (rings.size() >= depth_)
                throw GiveUp{"Delivery reachability stopped at the configured depth."};
            Fn before = bdd_.both(valid, bdd_.compose(rings.back(), next_));
            before = bdd_.either(rings.back(), bdd_.exists(before, inputsToDrop_));
            if (before == rings.back())
                break;
            rings.push_back(before);
        }
        if (goal == Goal::FromReset && bdd_.both(start_, rings.back()) == False)
            return {};
        return rings;
    }

    Fn eval(Fn f, const Functions& state) const {
        while (f > True)
            f = state[bdd_.level(f)] ? bdd_.high(f) : bdd_.low(f);
        return f;
    }

    DeliveryCheck::Step sample(const Functions& state) const {
        auto word = [&](const Functions& value) {
            std::string bits;
            for (auto it = value.rbegin(); it != value.rend(); ++it)
                bits += eval(*it, state) ? '1' : '0';
            return bits;
        };
        DeliveryCheck::Step step;
        step.edge = eval(sourceTurn_, state) ? 'S' : 'D';
        step.accept = eval(accept_, state);
        step.take = eval(take_, state);
        step.ready = eval(ready_, state);
        step.offer = eval(offer_, state);
        step.pending = eval(pending_, state);
        step.sent = word(sent_);
        step.received = word(received_);
        if (step.pending)
            step.expected = word(expected_);
        for (const auto& [name, value] : inputs_)
            step.inputs[name] = eval(value, state);
        return step;
    }

    void advance(Functions& state, Functions& scratch) const {
        for (size_t k = 0; k < state.size(); ++k)
            scratch[k] = inputsToDrop_[k] ? False : eval(next_[k], state);
        state.swap(scratch);
    }

    void follow(Functions& state, std::vector<DeliveryCheck::Step>& trace, const Functions& rings, Fn event,
                Fn guard = True) {
        auto pick = [&](Fn target) {
            if (target == False)
                throw GiveUp{"Could not reconstruct the delivery trace."};
            for (const auto& [level, high] : bdd_.shortest(target))
                state[level] = high;
        };
        if (state.empty()) {
            state.resize(next_.size(), False);
            pick(bdd_.both(start_, rings.back()));
        }
        const auto first = std::ranges::find_if(rings, [&](Fn ring) { return eval(ring, state) == True; });
        if (first == rings.end())
            throw GiveUp{"The delivery trace cannot reach the next event."};
        for (size_t i = size_t(first - rings.begin()) + 1; i; --i) {
            if (trace.size() >= depth_)
                throw GiveUp{"Delivery trace stopped at the configured depth."};
            Fn goal = i == 1 ? event : bdd_.both(guard, bdd_.compose(rings[i - 2], next_));
            Functions fixed = state;
            for (size_t k = 0; k < fixed.size(); ++k)
                if (inputsToDrop_[k])
                    fixed[k] = None;
            pick(bdd_.compose(goal, fixed));
            trace.push_back(sample(state));
            advance(state, fixed);
        }
    }

    // Minimize bit flips from a concrete input sample. A shortest BDD
    // cube minimizes the number of decisions, which can favor more flips.
    void closestInputs(Fn target, Functions& state) {
        std::unordered_map<Fn, size_t> memo;
        const auto cost = [&](auto&& self, Fn f) -> size_t {
            if (f <= True)
                return f == True ? 0 : state.size() + 1;
            if (const auto it = memo.find(f); it != memo.end())
                return it->second;
            effort_.spend(1);
            const bool bit = state[bdd_.level(f)];
            const auto best = std::min(self(self, bdd_.low(f)) + bit, self(self, bdd_.high(f)) + !bit);
            memo.emplace(f, best);
            return best;
        };
        while (target > True) {
            const auto k = bdd_.level(target);
            const auto same = state[k] ? bdd_.high(target) : bdd_.low(target);
            const auto other = state[k] ? bdd_.low(target) : bdd_.high(target);
            const bool flip = cost(cost, other) + 1 < cost(cost, same);
            state[k] ^= flip;
            target = flip ? other : same;
        }
    }

    DeliveryCheck::Recovery recover(const DeliveryOutcome& live, Functions state, const Functions& toCompletion,
                                    Fn completion) {
        DeliveryCheck::Recovery result;
        Functions scratch(state.size());
        const auto first = live.trace.begin() + *live.loop_start;
        for (auto it = first; it != live.trace.end(); ++it) {
            if (report_.clock_model == "free")
                state[bdd_.level(sourceTurn_)] = it->edge == 'S';
            for (const auto& [path, input] : inputs_)
                if (input > True)
                    state[bdd_.level(input)] = it->inputs.at(path);
            // Freeze the clock and the entire history up to this edge. Only
            // unfixed primary inputs may differ from the waiting sample.
            if (it->edge == (returning() ? 'S' : 'D') && eval(toCompletion.front(), state)) {
                scratch = state;
                for (const auto& [path, input] : inputs_)
                    if (input > True)
                        scratch[bdd_.level(input)] = None;
                const Fn target = bdd_.compose(completion, scratch);
                if (target == False)
                    throw GiveUp{"Could not reproduce completion at the selected edge."};
                closestInputs(target, state);
                result.trace.assign(first, it);
                result.trace.push_back(sample(state));
                for (const auto& [path, bit] : result.trace.back().inputs)
                    if (it->inputs.at(path) != bit)
                        result.changed_inputs.emplace(path, bit);
                return result;
            }
            advance(state, scratch);
        }
        // One full loop restored the entry state. A registered control can
        // need an earlier input change, or free clocks a different order.
        follow(state, result.trace, toCompletion, completion, waiting_);
        return result;
    }

    std::vector<DeliveryCheck::Step> acceptanceTrace(Fn event, Fn guard) {
        const auto rings = reach(event, guard);
        if (rings.empty())
            return {};
        Functions state;
        std::vector<DeliveryCheck::Step> trace;
        follow(state, trace, rings, event, guard);
        return trace;
    }

    void acceptanceModes() {
        // Keep the shortest witness for the whole rule. A failure on a
        // different input or a later edge must not change that verdict.
        for (const std::string name : {"missed_accept", "accept_without_offer", "accept_without_ready"}) {
            auto& mode = report_.failure_modes[name];
            if (name == report_.failure) {
                mode.status = "violated";
                mode.can_be_first = true;
                continue;
            }
            try {
                const Fn valid = bdd_.either(sourceTurn_, destTurn_);
                const Fn event = name == "missed_accept"          ? bdd_.both(bad_, accept_ ^ 1)
                                 : name == "accept_without_offer" ? bdd_.both(accept_, offer_ ^ 1)
                                                                  : bdd_.both(bdd_.both(accept_, offer_), ready_ ^ 1);
                mode.trace = acceptanceTrace(event, valid);
                if (mode.trace.empty()) {
                    mode.status = "proven";
                    continue;
                }
                mode.status = "violated";
                const auto mismatch = [](const DeliveryCheck::Step& step) {
                    return step.accept != (step.offer && step.ready);
                };
                if (std::none_of(mode.trace.begin(), mode.trace.end() - 1, mismatch)) {
                    mode.can_be_first = true;
                    continue;
                }
                // The shortest path may use an earlier bad handshake as a
                // shortcut. Prefer a longer independent reproduction.
                auto clean = acceptanceTrace(event, bdd_.both(valid, bad_ ^ 1));
                mode.can_be_first = !clean.empty();
                if (!clean.empty())
                    mode.trace = std::move(clean);
            } catch (const GiveUp& e) {
                // An unrestricted witness still proves reachability even
                // when the search for an error-free prefix hits its limit.
                mode.reason = e.reason;
            }
        }
    }

    void witness(const Functions& rings) {
        Functions state;
        std::vector<DeliveryCheck::Step> trace;
        follow(state, trace, rings, bad_);
        const auto& last = trace.back();
        if (report_.property == Property::Ready) {
            report_.failure = "early_ready";
            report_.reason = "The source advertised ready while the previous word was still pending.";
        } else if (report_.property == Property::Accept) {
            if (!last.accept) {
                report_.failure = "missed_accept";
                report_.reason = "The source did not accept an offer on a ready edge.";
            } else if (!last.offer) {
                report_.failure = "accept_without_offer";
                report_.reason = "The source accepted a word without an offer.";
            } else {
                report_.failure = "accept_without_ready";
                report_.reason = "The source accepted an offer while ready was low.";
            }
        } else if (!report_.progress_allow.empty()) {
            report_.failure = "deadline";
            report_.reason = "No take by the specified destination edge while " + report_.progress_allow +
                             " stayed high. The outstanding word is " + last.expected + ".";
        } else if (last.accept) {
            report_.failure = "overwrite";
            report_.reason = "A second offer was accepted before the first was consumed.";
        } else if (last.expected.empty()) {
            report_.failure = "unexpected_take";
            report_.reason = "The receiver consumed a word without an outstanding offer.";
        } else {
            report_.failure = "mismatch";
            report_.reason =
                "The receiver captured " + last.received + " but the accepted word was " + last.expected + ".";
        }
        report_.trace = std::move(trace);
        report_.status = "violated";
    }

public:
    DeliverySearch(slang::ast::Compilation& compilation, const ClockDatabase& clocks, BitModel& model,
                   DeliveryCheck& report, int depth, int nodes, int steps)
        : compilation_(compilation), clocks_(clocks), model_(model), report_(report),
          depth_(depth ? depth : HoldQuery{}.max_depth), effort_{steps ? steps : DefaultHoldMaxSteps, false},
          bdd_(effort_, nodes ? nodes : HoldQuery{}.bdd_nodes) {}

    static DeliveryCheck::Liveness eventual() {
        return {.status = "proven",
                .classification = "eventual",
                .reason = "Every continuously permitted offer is eventually taken if both clocks keep advancing."};
    }

    DeliveryCheck::Liveness liveness(const std::string& sent, const std::string& received) {
        const Fn completion = build(sent, received, true);
        if (returning() && reach(take_).empty())
            return {.reason = "No destination take is reachable to test the return to ready."};
        const auto enter = [&](Fn target) {
            return bdd_.both(bdd_.either(sourceTurn_, destTurn_), bdd_.compose(target, next_));
        };
        // Only complement a converged set. Every pending state outside it
        // has no possible continuation to the required handshake event.
        const auto toCompletion = reach(completion, waiting_, Goal::Closure);
        const Fn blocked = enter(bdd_.both(pending_, toCompletion.back() ^ 1));
        if (const auto prefix = reach(blocked); !prefix.empty()) {
            DeliveryCheck::Liveness result{
                .status = "violated",
                .classification = "blocked",
                .reason = returning()
                              ? "After a reachable take, no continuation can restore source readiness."
                              : "A reachable pending offer cannot be taken on any continuation with permission high."};
            Functions state;
            follow(state, result.trace, prefix, blocked);
            return result;
        }

        // Greatest fixed point of states that can wait through an S and
        // then a D, allowing any number of intervening waiting steps.
        Fn fair = pending_;
        for (size_t round = 0; fair != False; ++round) {
            if (round >= depth_)
                throw GiveUp{"Fair clock search stopped at the configured depth."};
            const auto edge = [&](Fn turn, Fn target) {
                return bdd_.both(bdd_.both(waiting_, turn), bdd_.compose(target, next_));
            };
            const Fn dest = edge(destTurn_, fair);
            const auto toDest = reach(dest, waiting_, Goal::Closure);
            const Fn source = edge(sourceTurn_, toDest.back());
            const auto toSource = reach(source, waiting_, Goal::Closure);
            if (fair != toSource.back()) {
                fair = toSource.back();
                continue;
            }
            const Fn entry = enter(fair);
            const auto prefix = reach(entry);
            if (prefix.empty())
                break;
            DeliveryCheck::Liveness result{
                .status = "violated",
                .classification = "starvation",
                .reason =
                    returning()
                        ? "The source can become ready, but a repeating sequence advances both clocks without a ready source edge."
                        : "A take remains possible, but a repeating sequence advances both clocks without a take."};
            Functions state;
            follow(state, result.trace, prefix, entry);
            // Compare all state bits, including the periodic phase. Inputs
            // are cleared after each event. Every round covers both clocks.
            std::map<Functions, size_t> visited;
            for (;;) {
                const auto [it, fresh] = visited.emplace(state, result.trace.size());
                if (!fresh) {
                    result.loop_start = it->second;
                    try {
                        result.recovery = recover(result, state, toCompletion, completion);
                    } catch (const GiveUp& e) {
                        result.recovery.emplace().reason = e.reason;
                    }
                    return result;
                }
                follow(state, result.trace, toSource, source, waiting_);
                follow(state, result.trace, toDest, dest, waiting_);
            }
        }
        if (returning())
            return {.status = "proven",
                    .classification = "eventual",
                    .reason = "Every take is followed by a ready source edge if both clocks keep advancing."};
        return eventual();
    }

    void run(const std::string& sent, const std::string& received) {
        const Fn traffic = build(sent, received);
        auto failure = reach(bad_);
        if (!failure.empty()) {
            witness(failure);
            if (report_.property == Property::Accept)
                acceptanceModes();
        } else if (sourceCheck()) {
            const bool ready = report_.property == Property::Ready;
            if (reach(traffic).empty()) {
                report_.reason = ready ? "No source acceptance is reachable to occupy the slot."
                                       : "No source edge with both ready and offer high is reachable.";
                return;
            }
            report_.status = "proven";
            report_.reason = ready ? "Ready is low on every source edge with an outstanding word."
                                   : "Acceptance matches ready AND offer on every source edge.";
        } else if (!report_.progress_allow.empty()) {
            if (reach(traffic).empty()) {
                report_.reason = "No continuously permitted transfer is reachable.";
                return;
            }
            report_.status = "proven";
            report_.reason = "Every continuously permitted offer meets the specified take deadline.";
        } else if (reach(traffic).empty()) {
            report_.reason = "No accepted and correctly consumed word is reachable.";
        } else {
            report_.status = "proven";
            report_.reason =
                "Every consumption matches a pending offer, no offer is overwritten and a transfer is reachable.";
        }
    }
};
} // namespace

void reviewDelivery(slang::ast::Compilation& compilation, const ClockDatabase& clocks,
                    const std::vector<DeliveryContract>& contracts, const std::string& top, int maxDepth, int nodeLimit,
                    int maxSteps, bool missingMode, std::vector<CrossingReport>& crossings) {
    BitModel model(compilation);
    const auto qualify = [&](std::string path) {
        std::ranges::replace(path, '/', '.');
        return path.starts_with(top + ".") ? path : top + "." + path;
    };
    const auto domain = [&](const std::string& path) -> ClockDomain* {
        const auto root = clocks.root_by_path.find(path);
        if (root != clocks.root_by_path.end())
            for (const auto& d : clocks.domains)
                if (d->source == root->second && d->edge == Edge::Posedge)
                    return d.get();
        return clocks.domainForSignal(path);
    };
    const auto review = [&](const DeliveryContract& c, Property property, const char* name) {
        const bool progress = property == Property::Progress;
        const bool returning = property == Property::Return;
        const bool source = property == Property::Ready || property == Property::Accept;
        auto check = std::make_shared<DeliveryCheck>();
        check->property = property;
        check->name = c.name;
        check->clock_model = c.periodic ? "periodic" : "free";
        check->source_clock = qualify(c.source_clock);
        check->dest_clock = qualify(c.dest_clock);
        check->reset = qualify(c.reset);
        check->reset_active = c.reset_active;
        check->accept = qualify(c.accept);
        check->take = qualify(c.take);
        if (returning || source)
            check->return_ready = qualify(c.return_ready);
        if (source)
            check->source_offer = qualify(c.source_offer);
        if (progress) {
            check->progress_allow = qualify(c.progress_allow);
            check->progress_source_edges = c.progress_source_edges;
            check->progress_dest_edges = c.progress_dest_edges;
        }
        auto& row = crossings.emplace_back();
        row.relationship = name;
        row.rule = "Data_" + row.relationship;
        row.source_signal = qualify(c.sent);
        row.dest_signal = qualify(c.received);
        if (source)
            row.path = {check->source_offer, check->return_ready, check->accept};
        else if (returning)
            row.path = {check->take, check->return_ready};
        else
            row.path = {check->accept, check->take};
        row.delivery_check = check;
        row.source_domain = domain(check->source_clock);
        row.dest_domain = domain(check->dest_clock);
        try {
            if (!clocks.isAsynchronous(row.source_domain, row.dest_domain))
                throw Unsupported{"Delivery requires independent clocks. Shared edges are not modeled.",
                                  check->source_clock, check->dest_clock};
            if (missingMode)
                throw Unsupported{"Case analysis could not be applied. Check the clock constraint diagnostics."};
            auto contract = *check;
            if (returning) {
                DeliveryOutcome& outcome = *check;
                outcome = DeliverySearch(compilation, clocks, model, *check, maxDepth, nodeLimit, maxSteps)
                              .liveness(row.source_signal, row.dest_signal);
            } else {
                DeliverySearch(compilation, clocks, model, *check, maxDepth, nodeLimit, maxSteps)
                    .run(row.source_signal, row.dest_signal);
            }
            if (progress && check->status == "proven") {
                check->liveness = DeliverySearch::eventual();
            } else if (progress && check->status == "violated") {
                // Start with fresh budgets. A diagnostic stop cannot erase
                // the independently established finite deadline violation.
                auto& live = check->liveness.emplace();
                try {
                    live = DeliverySearch(compilation, clocks, model, contract, maxDepth, nodeLimit, maxSteps)
                               .liveness(row.source_signal, row.dest_signal);
                } catch (const GiveUp& e) {
                    live.reason = e.reason;
                } catch (const Unsupported& e) {
                    live.reason = e.reason;
                } catch (const BitGraph::TooLarge& e) {
                    live.reason = e.what();
                }
            }
        } catch (const Unsupported& e) {
            check->status = "unsupported";
            check->reason = e.reason;
            for (const auto& binding : c.bindings) {
                const auto signal = qualify(binding.value);
                if (signal == e.signal || signal == e.other)
                    check->reason +=
                        " Check " + binding.key + " at " + c.filename + ":" + std::to_string(binding.line) + ".";
            }
        } catch (const GiveUp& e) {
            check->reason = e.reason;
        } catch (const BitGraph::TooLarge& e) {
            check->reason = e.what();
        }
        row.rationale =
            "Data " + row.relationship + " " + check->name + " (" + check->clock_model + "): " + check->reason;
        if (check->liveness)
            row.rationale += " " + check->liveness->reason;
        if (check->status == "violated") {
            row.category = ViolationCategory::Violation;
            row.severity = Severity::High;
            row.id = "VIOLATION-";
            if (property == Property::Ready)
                row.recommendation = "Check the busy flag and when the single slot is released after a take.";
            else if (property == Property::Accept)
                row.recommendation = "Compare " + check->accept + " with " + check->return_ready + " AND " +
                                     check->source_offer + " on the final source edge.";
            else if (returning)
                row.recommendation = "Trace the acknowledgment from " + check->take + " back to " +
                                     check->return_ready + " on the source clock. Check the ready enable.";
            else
                row.recommendation = progress ? "Replay the edge order with " + check->progress_allow +
                                                    " high. Check the " + std::to_string(c.progress_source_edges) +
                                                    " source / " + std::to_string(c.progress_dest_edges) +
                                                    " destination edge deadline and the take logic."
                                              : "Review the accept and take edges in the delivery trace.";
        } else if (check->status == "proven") {
            row.category = ViolationCategory::Info;
            row.severity = Severity::Info;
            row.id = "INFO-";
        } else {
            row.category = ViolationCategory::Caution;
            row.severity = Severity::Medium;
            row.id = "CAUTION-";
            row.recommendation = "Check the transfer bindings, assumptions and search limits.";
        }
        for (unsigned char ch : row.relationship)
            row.id += char(std::toupper(ch));
        row.id += '-';
    };
    for (const auto& c : contracts) {
        review(c, Property::Delivery, "delivery");
        if (!c.progress_allow.empty())
            review(c, Property::Progress, "progress");
        if (!c.return_ready.empty())
            review(c, Property::Return, "return");
        if (!c.source_offer.empty()) {
            review(c, Property::Ready, "ready");
            review(c, Property::Accept, "accept");
        }
    }
}
} // namespace sv_cdccheck
