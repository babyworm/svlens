#include "bdd.h"
#include "gray_proof.h"
#include "hold_search.h"
#include "sgdc_signal.h"

#include "sv-cdccheck/sync_verifier.h"
#include "sv-cdccheck/waiver.h"

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/ValueSymbol.h"
#include "slang/ast/types/Type.h"

#include <algorithm>
#include <map>
#include <regex>

namespace sv_cdccheck {
namespace {

using slang::ast::ValueSymbol;

// Schedule primary edges. The existing FF equations decide which edges
// pass the latch. Check the raw enable before accepting a mode simplification.
const ClockSource* gateRoot(BitModel& model, const HoldQuery& query, const ClockDatabase& db, const FFNode& ff,
                            const Word& word, bool& fixed) {
    const auto branch = db.gate_branches.find(ff.clock_path);
    if (word.empty() || branch == db.gate_branches.end() || !branch->second.gated)
        return nullptr;
    const auto& path = branch->second.origin;
    const auto root = db.root_by_path.find(path);
    if (root == db.root_by_path.end() || !root->second)
        return nullptr;

    auto& raw = query.original_model ? query.original_model() : model;
    const auto localEnable = [](BitModel& m, const BitModel::Clocking& gate) -> const BitGraph::Leaf* {
        const auto en = gate.latches.front().second;
        if ((en & 1) || m.graph.node(en).kind != BitGraph::Kind::Register)
            return nullptr;
        const auto& c = m.clocking(en);
        if (c.problem || c.edge != gate.edge || c.runs != BitGraph::True || c.gate != BitGraph::True ||
            !c.latches.empty())
            return nullptr;
        return &m.graph.leafOf(en);
    };
    for (Bit bit : word) {
        const auto leaf = model.graph.leafOf(bit);
        if (!leaf.symbol)
            return nullptr;
        const auto original = raw.value(*leaf.symbol);
        if (leaf.bit >= original.size() || raw.graph.node(original[leaf.bit]).kind != BitGraph::Kind::Register)
            return nullptr;
        const auto& c = raw.clocking(original[leaf.bit]);
        if (c.problem || c.runs != BitGraph::True || c.latches.size() != 1 || (c.edge & 1) ||
            raw.graph.node(c.edge).kind != BitGraph::Kind::Input)
            return nullptr;
        const auto clock = raw.graph.leafOf(c.edge);
        const auto& folded = model.clocking(bit);
        if (!clock.symbol || folded.problem || (folded.edge & 1) || folded.latches.size() != 1 ||
            model.graph.node(folded.edge).kind != BitGraph::Kind::Input)
            return nullptr;
        const auto select = BitModel::selectOf(*clock.symbol, clock.bit);
        if (clock.symbol->getHierarchicalPath() + select != path ||
            (root->second->origin_signal != path &&
             root->second->origin_signal != std::string(clock.symbol->name) + select))
            return nullptr;
        const auto& pin = model.graph.leafOf(folded.edge);
        if (pin.symbol != clock.symbol || pin.bit != clock.bit)
            return nullptr;
        const auto enable = c.latches.front().second;
        if (raw.graph.node(enable).kind == BitGraph::Kind::Input && query.original_inputs) {
            const auto& pins = query.original_inputs();
            const auto level = pins.find(enable >> 1);
            if (level == pins.end() || level->second == bool(enable & 1) || folded.gate != BitGraph::True)
                return nullptr;
            fixed = true;
        } else {
            const auto* before = localEnable(raw, c);
            const auto* after = query.original_model ? localEnable(model, folded) : before;
            if (!before || !after || !before->symbol || before->symbol != after->symbol || before->bit != after->bit)
                return nullptr;
            // An assumed FF value would replace the gate's actual pulse sequence.
            for (const auto& mode : query.case_assumptions)
                if ((mode.bit >> 1) == (folded.gate >> 1))
                    return nullptr;
        }
    }
    return root->second;
}

void reviewPeriodic(HoldCheck::Periodic& p, BitModel& model, const HoldQuery& query, const FFNode& source,
                    const FFNode& dest, const std::string& order, const ClockDatabase* db) {
    p.original_edges = order;
    bool sourceGate = false, destGate = false, fixed = false;
    const auto period = [&](const FFNode& ff, const Word& word, bool& gated) {
        const auto* root = ff.domain ? ff.domain->source : nullptr;
        if (db && root && root->declaration == ClockSource::Declaration::Inferred && !root->master &&
            !root->is_unsafe_comb_clock && root->type != ClockSource::Type::Generated) {
            root = gateRoot(model, query, *db, ff, word, fixed);
            gated = true;
        }
        if (!root || root->type != ClockSource::Type::Primary || root->is_unsafe_comb_clock || root->master ||
            root->declaration == ClockSource::Declaration::Inferred)
            return 0.0;
        return root->period_ns.value_or(0);
    };
    const auto src = period(source, query.payload, sourceGate), dst = period(dest, query.capture, destGate);
    const auto schedule = holdSchedule(src, dst);
    if (!schedule) {
        p.reason = "Requires two declared primary clock periods in integer fs with at most " +
                   std::to_string(MaxScheduleEdges) + " edges per cycle.";
        return;
    }
    const auto primary = [&](const Word& word, bool gated) {
        return std::ranges::all_of(word, [&](Bit bit) {
            const auto& c = model.clocking(bit);
            return !c.problem && c.runs == BitGraph::True &&
                   (gated || (c.gate == BitGraph::True && c.latches.empty())) &&
                   model.graph.node(c.edge).kind == BitGraph::Kind::Input;
        });
    };
    if (!primary(query.payload, sourceGate) || !primary(query.capture, destGate) || order.empty() ||
        order.find('?') != std::string::npos) {
        p.reason = "Requires a trace on two primary clocks with supported clock enables.";
        return;
    }
    if (sourceGate || destGate)
        p.assumptions.emplace_back("S and D count primary edges. Each latch samples its enable before the edge.");
    if (fixed)
        p.assumptions.emplace_back(
            "The fixed gate enable is active during the low phase before the first rising edge.");
    p.source_period_ns = src;
    p.dest_period_ns = dst;
    p.cycle_edges = schedule->size();
    p.original_order_possible = schedule->admits(order);
    p.assumptions.emplace_back(
        "Both clocks run continuously at their declared periods with arbitrary initial phase and no coincident active edges.");
    p.assumptions.emplace_back("Clocked updates settle before the next edge. No metastability is modeled.");
    p.status = "unproven";
    auto bounded = query;
    bounded.schedule = schedule;
    HoldInputs scratch;
    auto alt = searchHold(model, bounded, scratch);
    auto& check = alt.check;
    p.reason = check.reason + alt.caveat;
    p.resource_limit = check.resource_limit;
    p.clock_replay = check.clock_replay;
    p.step_limit = check.step_limit;
    p.assumptions.insert(p.assumptions.end(), check.assumptions.begin(), check.assumptions.end());
    if (check.status == HoldCheck::Status::Proven && !alt.no_condition) {
        p.status = "proven";
    } else if (check.status == HoldCheck::Status::Violated) {
        if (alt.edge_order.empty() || alt.edge_order.size() != check.trace.size() ||
            !schedule->admits(alt.edge_order)) {
            p.reason = "Could not replay the counterexample at the declared periods.";
            return;
        }
        p.edges = std::move(alt.edge_order);
        p.trace = std::move(check.trace);
        p.capture_window = std::move(check.capture_window);
        p.waveform = std::move(check.waveform);
        p.status = "violated";
    }
}

// The register bits of a flop: those of its variable that its writes reach and its always
// block clocks. A bit that is not modelled stays, as this block may write it.
Word registerBits(BitModel& model, const FFNode& ff) {
    if (!ff.variable || !ff.block)
        return {};
    const auto word = model.value(*ff.variable);
    std::vector<bool> written(word.size());
    for (const auto* target : ff.targets) {
        const auto bits = word.empty() ? std::vector<bool>() : model.written(*target);
        if (bits.size() != word.size())
            return {};
        for (size_t i = 0; i < bits.size(); ++i)
            written[i] = written[i] || bits[i];
    }
    Word out;
    for (size_t i = 0; i < word.size(); ++i) {
        const auto kind = model.graph.node(word[i]).kind;
        if (written[i] && (kind == BitGraph::Kind::Opaque ||
                           (kind == BitGraph::Kind::Register && model.clocking(word[i]).block == ff.block)))
            out.push_back(word[i]);
    }
    return out;
}

// Check the complete clocked body. The load list alone omits writes
// of constants, and a second statement may bypass the port request.
const ValueSymbol* portRequest(const FFNode& ff) {
    using namespace slang::ast;
    if (!ff.block || (ff.block->procedureKind != ProceduralBlockKind::Always &&
                      ff.block->procedureKind != ProceduralBlockKind::AlwaysFF))
        return nullptr;
    const auto* body = ff.block->getBody().as_if<TimedStatement>();
    const auto* event = body ? body->timing.as_if<SignalEventControl>() : nullptr;
    if (!event || event->edge == EdgeKind::None || event->iffCondition)
        return nullptr;
    const Statement* stmt = &body->stmt;
    while (true) {
        if (const auto* block = stmt->as_if<BlockStatement>();
            block && block->blockKind == StatementBlockKind::Sequential)
            stmt = &block->body;
        else if (const auto* list = stmt->as_if<StatementList>(); list && list->list.size() == 1)
            stmt = list->list.front();
        else
            break;
    }
    const auto* branch = stmt->as_if<ConditionalStatement>();
    if (!branch || branch->ifFalse || branch->conditions.size() != 1 || branch->conditions.front().pattern)
        return nullptr;
    const auto* req = branch->conditions.front().expr->as_if<NamedValueExpression>();
    if (!req)
        return nullptr;
    // A write scheduled before reset can complete after the port closes.
    bool timed = false;
    branch->ifTrue.visit(makeVisitor(
        [&]<slang::IsAnyOf<TimedStatement, WaitStatement, WaitOrderStatement> T>(auto&, const T&) { timed = true; },
        [&](auto&, const AssignmentExpression& e) { timed |= e.timingControl != nullptr; },
        [&](auto&, const CallExpression&) { timed = true; }));
    return timed ? nullptr : &req->symbol;
}

const ValueSymbol* disabledPort(const FFNode& ff, const BitModel::ScalarLevels& levels) {
    const auto* req = portRequest(ff);
    if (!req)
        return nullptr;
    const auto it = levels.find(req);
    return it != levels.end() && !it->second ? it->first : nullptr;
}

std::string lowerCase(std::string name) {
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return name;
}

// Names such as test_en_i, testmode, scan_cg_en or dft_mode, but not latest.
bool namedLikeTest(const std::string& name) {
    static const std::regex test("(^|[^a-z])(test|scan|dft)");
    return std::regex_search(lowerCase(name), test);
}

// Names such as rst_ni, aresetn, wrst_n, sys_rst2_b, nTRST or por, but not first, burst or port.
// One that n or ni marks as active low is a reset at 0 only.
bool namedLikeReset(std::string name, bool level) {
    static const std::regex other("first|burst|worst|port"), reset("(reset|rst|por)([a-z]|ni)?([^a-z]|$)"),
        low("(^|[^a-z]|reset|rst|por)ni?([^a-z]|$)");
    name = std::regex_replace(lowerCase(name), other, "");
    return std::regex_search(name, reset) && !(level && std::regex_search(name, low));
}

using sgdc_detail::lookupValueSymbol;
using sgdc_detail::resolveSignalBits;

// Resolve 1-bit scalar SGDC set_case_analysis targets directly to ValueSymbols
// so BitModel simplifies clock gates and muxes before hold search runs.
void collectScalarCaseLevels(slang::ast::Compilation& compilation, const ClockDatabase* db,
                             BitModel::ScalarLevels& scalarLevels) {
    if (!db || db->sgdc_case_analysis.empty())
        return;
    for (const auto& [path, high] : db->sgdc_case_analysis) {
        const auto* signal = lookupValueSymbol(compilation, path);
        if (!signal || signal->getHierarchicalPath() != path)
            continue;
        if (!signal->getType().isIntegral() || signal->getType().getBitWidth() != 1)
            continue;
        scalarLevels.emplace(signal, high);
    }
}

// The resets by the SGDC declarations, or else by the names of the inputs. A declaration can also
// name what the input drives, such as the port of a child.
ResetPins resetPins(BitModel& model, slang::ast::Compilation& compilation, const ClockDatabase* db,
                    std::vector<HoldQuery::DeclaredReset>* internalResets = nullptr,
                    std::vector<HoldQuery::CaseAssumption>* extraCases = nullptr,
                    const BitModel::ScalarLevels* scalarLevels = nullptr) {
    using namespace slang::ast;
    // The asserted level by the width of the declaration, empty if two of one width differ.
    using Declared = std::map<size_t, std::optional<bool>>;
    std::map<std::pair<const ValueSymbol*, uint32_t>, Declared> declared;
    std::map<std::string, bool> resets; // in an order that is the same everywhere
    if (db)
        resets.insert(db->sgdc_resets.begin(), db->sgdc_resets.end());
    for (const auto& [path, high] : resets) {
        const auto resolved = resolveSignalBits(model, compilation, path);
        const bool synchronous = db && db->sgdc_reset_sync.contains(path) ? db->sgdc_reset_sync.at(path) : false;
        for (const Bit x : resolved.bits) {
            if (model.graph.node(x).kind == BitGraph::Kind::Input) {
                const auto& pin = model.graph.leafOf(x);
                const bool level = high != bool(x & 1);
                const auto [known, added] = declared[{pin.symbol, pin.bit}].try_emplace(resolved.bits.size(), level);
                if (!added && known->second != level)
                    known->second = std::nullopt;
            }
            if (internalResets && !BitGraph::isConstant(x)) {
                internalResets->push_back({x, high, synchronous, path});
            }
        }
    }
    if (db && extraCases) {
        for (const auto& [path, high] : db->sgdc_case_analysis) {
            const auto resolved = resolveSignalBits(model, compilation, path);
            if (!resolved.symbol || (scalarLevels && resolved.whole_scalar && scalarLevels->contains(resolved.symbol)))
                continue;
            for (const Bit x : resolved.bits)
                if (!BitGraph::isConstant(x))
                    extraCases->push_back({x, high, path});
        }
    }
    return [declared](const ValueSymbol& input, uint32_t bit, bool level) {
        if (const auto it = declared.find({&input, bit}); it != declared.end())
            for (const auto& [width, high] : it->second) // that of a bit overrides that of its word
                if (high)
                    return *high == level;
        return namedLikeReset(std::string(input.name) + BitModel::selectOf(input, bit), level);
    };
}

// Shared by all rows in a pass. Keep the initial share large enough for
// PULP's Gray-code FIFOs. Only budget-limited cases get a second pass.
constexpr size_t TotalEffort = size_t(1) << 26;
constexpr int MaxModels = 16;

// The logic of the design. It grows with every question about it, so one that outgrows its limit is asked again on a new
// model: an answer does not depend on the questions before it.
struct Logic {
    slang::ast::Compilation& compilation;
    const ClockDatabase* clock_db;
    BitModel::ScalarLevels scalar_levels{};
    std::vector<std::string> model_case_names{};
    std::vector<std::string> input_case_names{};
    std::optional<BitModel> model = std::nullopt;
    ResetPins is_reset = nullptr;
    std::vector<HoldQuery::DeclaredReset> declared_resets{};
    std::vector<HoldQuery::CaseAssumption> case_assumptions{};
    HoldInputs inputs{};

    // Only the arbitrary-state sender proof is independent of the reader.
    // All SGDC bindings live as long as this bit model. A receiver sharing
    // a binding loses that assumption in Search, so it must be rechecked.
    std::unordered_set<uint32_t> bound_nodes{};
    std::unordered_map<const FFNode*, std::pair<size_t, HoldCheck>> retained{};

    std::optional<HoldCheck> checkSource(const FFNode& source, const HoldQuery& query, HoldCheck& failure) {
        const bool reusable = !query.capture.empty() &&
                              std::ranges::none_of(query.capture, [&](Bit x) { return bound_nodes.contains(x >> 1); });
        if (reusable) {
            const auto it = retained.find(&source);
            if (it != retained.end() && it->second.first == query.effort)
                return it->second.second;
        }
        auto check = sourceInvariant(*model, query, inputs, &failure);
        if (reusable && check && check->source_invariant && retained.size() < 256)
            retained.insert_or_assign(&source, std::pair{query.effort, *check});
        return check;
    }

    // `models` counts those that the questions of one kind had made.
    template <typename Question> auto ask(int& models, const Question& question) {
        while (true) {
            const bool fresh = !model;
            try {
                if (fresh) {
                    if (++models > MaxModels)
                        throw BitGraph::TooLarge();
                    if (scalar_levels.empty())
                        model.emplace(compilation);
                    else
                        model.emplace(compilation, scalar_levels);
                    input_case_names.clear();
                    if (clock_db && !clock_db->sgdc_case_analysis.empty())
                        model->bindInputBits(clock_db->sgdc_case_analysis, input_case_names);
                    declared_resets.clear();
                    case_assumptions.clear();
                    is_reset =
                        resetPins(*model, compilation, clock_db, &declared_resets, &case_assumptions, &scalar_levels);
                    for (const auto& r : declared_resets)
                        bound_nodes.insert(r.bit >> 1);
                    for (const auto& c : case_assumptions)
                        bound_nodes.insert(c.bit >> 1);
                }
                return question(*model);
            } catch (const std::exception&) { // too large, or a defect here, which must not cost the whole report
                model.reset();
                retained.clear();
                bound_nodes.clear();
                inputs = {};
                declared_resets.clear();
                case_assumptions.clear();
                if (fresh)
                    throw;
            }
        }
    }
};

} // namespace

HoldRetryPlan holdRetryEffort(size_t total, size_t pending, size_t maxSteps) {
    if (!pending || pending >= total)
        return {};
    const size_t previous = TotalEffort / total;
    const size_t next = std::min(maxSteps, TotalEffort / pending);
    if (next <= previous)
        return {};
    // Reserve half only if the first retry can still double the original
    // share. Equal halves prevent rounding from triggering an identical pass.
    const size_t half = TotalEffort / 2 / pending;
    if (next < maxSteps && half && half >= 2 * previous)
        return {half, TotalEffort / 2};
    return {next, 0};
}

size_t holdExtraEffort(size_t extraSteps, size_t pending, size_t previous, size_t maxSteps) {
    const auto next = pending ? std::min(maxSteps, extraSteps / pending) : 0;
    return next > previous ? next : 0;
}

// What analyze() asks about pointers and synchronizers.
struct SyncVerifier::PointerLogic : Logic {
    // For all the pointers, for the storage of all the FIFOs and for all the first stages: a few seconds each.
    struct Budget {
        size_t steps = size_t(1) << 27;
        int models = 0;
    } pointers, storage, stages, holds, rings, selectors;
    std::unique_ptr<PointerLogic> unconstrained;

    // Structural tests must see a changing pin even in a fixed SGDC mode.
    PointerLogic& rtl() {
        if (!clock_db || clock_db->sgdc_case_analysis.empty())
            return *this;
        if (!unconstrained)
            unconstrained.reset(new PointerLogic{{compilation, nullptr}});
        return *unconstrained;
    }

    std::unordered_map<const FFNode*, size_t> ring_sizes;
    std::unordered_map<const FFEdge*, std::vector<int>> direct_readers;
    std::unordered_map<const FFEdge*, std::optional<int>> direct_captures;

    // Asks within a part of the budget. Without an answer, that is the default of its type.
    template <typename Question> auto prove(Budget& budget, const Question& question) {
        const size_t limit = std::min(MaxGrayEffort, budget.steps);
        Effort effort{limit, true};
        decltype(question(*model, effort)) answer{};
        try {
            answer = ask(budget.models, [&](BitModel& bits) {
                effort.left = limit;
                return question(bits, effort);
            });
        } catch (const GiveUp&) {         // too many steps
        } catch (const std::exception&) { // the logic behind these registers alone outgrows the model
        }
        budget.steps -= limit - effort.left;
        return answer;
    }
};

void SyncVerifier::modelPointers(slang::ast::Compilation* compilation) {
    pointer_logic_.reset(compilation ? new PointerLogic{{*compilation, clock_db_}} : nullptr);
}

const ValueSymbol* SyncVerifier::countBehind(const FFNode& ff) {
    const auto [it, added] = counts_.try_emplace(&ff);
    if (added && pointer_logic_ && ff.width > 1)
        it->second = pointer_logic_->prove(pointer_logic_->pointers, [&](BitModel& model, Effort& effort) {
            const auto count = countOf(model, registerBits(model, ff), pointer_logic_->is_reset, effort);
            return count.empty() ? nullptr : model.graph.leafOf(count[0]).symbol;
        });
    return it->second;
}

size_t SyncVerifier::grayRingSize(const FFNode& ff) {
    if (!pointer_logic_ || ff.width < 2 || ff.width > 8)
        return 0;
    const auto [it, added] = pointer_logic_->ring_sizes.try_emplace(&ff);
    if (added)
        it->second = pointer_logic_->prove(pointer_logic_->rings, [&](BitModel& model, Effort& effort) {
            return grayRingSlots(model, registerBits(model, ff), pointer_logic_->is_reset, effort);
        });
    return it->second;
}

std::optional<bool> SyncVerifier::writesWhenFull(const FFNode& write_pointer, const FFNode& storage,
                                                 const FFNode& read_pointer) {
    if (!pointer_logic_)
        return std::nullopt;
    return pointer_logic_->prove(pointer_logic_->storage, [&](BitModel& model, Effort& effort) {
        // The code of a pointer and the count behind it.
        auto registersOf = [&](const FFNode& pointer) {
            auto out = registerBits(model, pointer);
            Word count;
            if (const auto form = ff_by_declared_path_.find(pointer.gray_counter);
                form != ff_by_declared_path_.end() && form->second)
                count = registerBits(model, *form->second);
            else if (const auto proof = counts_.find(&pointer); proof != counts_.end() && proof->second)
                count = model.value(*proof->second);
            for (const Bit x : count)
                if (std::ranges::find(out, x) == out.end())
                    out.push_back(x);
            return out;
        };
        return sv_cdccheck::writesWhenFull(model, registersOf(write_pointer), registerBits(model, storage),
                                           registersOf(read_pointer), effort);
    });
}

std::optional<bool> SyncVerifier::readsTwice(const FFNode& first, const FFNode& second,
                                             const std::function<bool(int)>& matters) {
    if (!pointer_logic_)
        return std::nullopt;
    return pointer_logic_->prove(pointer_logic_->stages, [&](BitModel& model, Effort& effort) {
        const auto stage = registerBits(model, first);
        std::unordered_set<Bit> own;
        for (size_t i = 0; i < stage.size(); ++i)
            if (matters(int(i)))
                own.insert(stage[i]);
        return sv_cdccheck::readsTwice(model, stage, own, registerBits(model, second), effort);
    });
}

static bool canReach(BitModel& model, const Word& source, Bit bit, Effort& effort) {
    // Charge only the visited nodes. A fixed price per question would
    // make a verdict depend on how many receivers come first.
    constexpr size_t limit = 1 << 16;
    size_t steps = limit;
    const bool unaffected = model.unaffectedBy(source, bit, steps);
    effort.spend(limit - steps);
    return !unaffected;
}

// Whether two bits of a source that reaches the receiver bit do so.
static bool twoCanReach(BitModel& model, Word source, Bit bit, Effort& effort) {
    // Most often the logic names a single one.
    source = model.readBy(bit, source);
    effort.spend(source.size());
    while (source.size() > 1) {
        const auto middle = source.begin() + std::ssize(source) / 2;
        Word low(source.begin(), middle), high(middle, source.end());
        const bool first = canReach(model, low, bit, effort), second = canReach(model, high, bit, effort);
        if (first == second)
            return first;
        source = first ? std::move(low) : std::move(high);
    }
    return false;
}

// Which inputs of one receiver never reach it. Without `all`, there is no answer if two of them can reach the same bit.
// shortcut: all bits share one budget, so a receiver of several thousand bits behind arithmetic can go without an
// answer. Ask input by input if that occurs in practice.
std::optional<SyncVerifier::Reach> SyncVerifier::absentInputs(const std::vector<const FFEdge*>& inputs,
                                                              bool all) const {
    if (!pointer_logic_ || inputs.empty() || !inputs[0]->dest->variable ||
        std::ranges::any_of(inputs, [](const FFEdge* input) { return !input->source->variable; }))
        return std::nullopt;
    auto& logic = pointer_logic_->rtl();
    return logic.prove(logic.selectors, [&](BitModel& model, Effort& effort) -> std::optional<Reach> {
        std::vector<Word> sources;
        for (const auto* input : inputs)
            if (sources.push_back(registerBits(model, *input->source)); sources.back().empty())
                return std::nullopt;
        const auto receiver = registerBits(model, *inputs[0]->dest);
        std::vector<bool> used(inputs.size()), mixed(inputs.size());
        for (size_t i = 0; all && i < inputs.size(); ++i)
            mixed[i] = mixesOwnBits(*inputs[i]);
        Reach reach;
        for (const Bit bit : receiver) {
            if (model.graph.node(bit).kind != BitGraph::Kind::Register)
                return std::nullopt;
            bool taken = false;
            for (size_t i = 0; i < inputs.size(); ++i) {
                // Once a bit is shared, only an input that has reached nothing yet matters.
                if ((reach.shared && used[i]) || !canReach(model, sources[i], bit, effort))
                    continue;
                reach.shared = reach.shared || taken || (mixed[i] && twoCanReach(model, sources[i], bit, effort));
                if (reach.shared && !all)
                    return std::nullopt;
                taken = used[i] = true;
            }
        }
        if (receiver.empty())
            return std::nullopt;
        for (size_t i = 0; i < inputs.size(); ++i)
            if (!used[i])
                reach.absent.push_back(inputs[i]);
        return reach;
    });
}

// Ignore a structural guard only when the complete capture logic blocks it.
// A case assumption must never silently turn a selector into a permanent tie.
bool SyncVerifier::selectorAbsent(const FFEdge& control) const {
    if (!pointer_logic_ || !control.source->variable || !control.dest->variable)
        return false;
    auto& logic = pointer_logic_->rtl();
    return logic.prove(logic.selectors, [&](BitModel& model, Effort& effort) {
        const auto source = registerBits(model, *control.source), receiver = registerBits(model, *control.dest);
        return !source.empty() && receiver.size() == 1 &&
               model.graph.node(receiver[0]).kind == BitGraph::Kind::Register &&
               !canReach(model, source, receiver[0], effort);
    });
}

// A crowded first stage can lose the launch bit during structural tracing.
// Recover a unique scalar copy only when the whole word is direct wiring.
std::optional<int> SyncVerifier::directCaptureBit(const FFEdge& incoming) const {
    if (!pointer_logic_ || incoming.source->width != 1 || incoming.dest->width <= 1 || incoming.has_comb_logic ||
        incoming.control_only || incoming.indexed_write || incoming.indexed_read || incoming.dest->self_shift ||
        incoming.dest->overlaps || !incoming.dest->variable || !incoming.dest->variable->getType().isSimpleBitVector())
        return std::nullopt;
    const auto [it, fresh] = pointer_logic_->direct_captures.try_emplace(&incoming);
    if (fresh) {
        it->second =
            pointer_logic_->prove(pointer_logic_->stages, [&](BitModel& model, Effort& effort) -> std::optional<int> {
                const auto from = registerBits(model, *incoming.source), to = registerBits(model, *incoming.dest);
                if (from.size() != 1 || std::ssize(to) != incoming.dest->bitSpan() ||
                    model.graph.node(from[0]).kind != BitGraph::Kind::Register)
                    return {};
                effort.spend(to.size());
                std::optional<int> found;
                for (int i = 0; i < std::ssize(to); ++i) {
                    if (model.graph.node(to[i]).kind != BitGraph::Kind::Register || model.clocking(to[i]).problem)
                        return {};
                    const auto d = model.next(to[i]);
                    if ((d & 1) || model.graph.node(d).kind != BitGraph::Kind::Register)
                        return {};
                    if (d == from[0]) {
                        if (found)
                            return {};
                        found = i;
                    }
                }
                return found;
            });
    }
    return it->second;
}

// Whether one of the `loaded` bits is all that each bit of `receiver` takes, apart from its own value and constants, as
// in `q <= en ? d : q;`. A copy that a later write always overrides does not count. Conditions are not compared, so one
// that conditional writes override together does.
static bool copiesOrHolds(BitModel& model, const Word& receiver, const std::unordered_set<Bit>& loaded,
                          const ResetPins& is_reset, Effort& effort) {
    using Kind = BitGraph::Kind;
    const auto& g = model.graph;
    if (receiver.empty() || std::ranges::any_of(receiver, [&](Bit bit) {
            return g.node(bit).kind != Kind::Register || model.clocking(bit).problem ||
                   model.clocking(bit).edge != model.clocking(receiver[0]).edge;
        }))
        return false;
    // Only other registers of the same clock edge may select. An input pin or a register of another clock can change
    // at the capture, and so can the value that is loaded.
    std::unordered_set<Bit> local;
    auto isLocal = [&](Bit root) {
        Word pending{root & ~1u}, seen;
        while (!pending.empty()) {
            const Bit x = pending.back();
            pending.pop_back();
            if (BitGraph::isConstant(x) || !local.insert(x).second)
                continue;
            seen.push_back(x);
            effort.spend(1);
            const auto n = g.node(x);
            if (BitGraph::isLeaf(n)) {
                if (n.kind == Kind::Register && !loaded.contains(x) &&
                    std::ranges::find(receiver, x) == receiver.end() && !model.clocking(x).problem &&
                    model.clocking(x).edge == model.clocking(receiver[0]).edge)
                    continue;
                for (const Bit y : seen)
                    local.erase(y);
                return false;
            }
            pending.insert(pending.end(), {n.a & ~1u, n.b & ~1u});
            if (n.kind == Kind::Mux)
                pending.push_back(n.c & ~1u);
        }
        return true;
    };
    // `x & reset_n` is a constant while the reset is active.
    auto clears = [&](Bit x) {
        if (g.node(x).kind != Kind::Input)
            return false;
        const auto& leaf = g.leafOf(x);
        return leaf.symbol && is_reset(*leaf.symbol, leaf.bit, x & 1);
    };
    return std::ranges::all_of(receiver, [&](Bit dest) {
        std::optional<Bit> source;
        std::unordered_set<Bit> seen;
        Word values{model.next(dest)};
        while (!values.empty()) {
            const Bit value = values.back(), inverted = value & 1;
            values.pop_back();
            if (value == dest || BitGraph::isConstant(value) || !seen.insert(value).second)
                continue;
            effort.spend(1);
            const auto n = g.node(value);
            if (loaded.contains(value) && (!source || source == value))
                source = value;
            else if (n.kind == Kind::Mux && isLocal(n.a))
                values.insert(values.end(), {n.b ^ inverted, n.c ^ inverted});
            else if (n.kind == Kind::And && (clears(n.a) || isLocal(n.a)))
                values.push_back(n.b ^ inverted);
            else if (n.kind == Kind::And && (clears(n.b) || isLocal(n.b)))
                values.push_back(n.a ^ inverted);
            else
                return false;
        }
        return source.has_value();
    });
}

static bool isHold(const BitRoute& own) {
    return own.positional && !own.control && own.src_lo == own.dst_lo;
}

// As in `s <= en ? d : s;`, for a first stage.
bool SyncVerifier::holdsBetweenLoads(const FFNode& ff) const {
    const auto inputs = data_to_.find(&ff);
    if (!pointer_logic_ || !ff.variable || ff.self_shift || ff.overlaps || ff.own_routes.empty() ||
        !ff.own_controls.empty() || inputs == data_to_.end() || !std::ranges::all_of(ff.own_routes, isHold) ||
        std::ranges::any_of(inputs->second, [](const FFEdge* input) { return !input->source->variable; }))
        return false;
    return pointer_logic_->prove(pointer_logic_->holds, [&](BitModel& model, Effort& effort) {
        std::unordered_set<Bit> loaded;
        for (const auto* input : inputs->second)
            if (!sameCaptureDomain(input->source->domain, ff.domain))
                for (const Bit bit : registerBits(model, *input->source))
                    loaded.insert(bit);
        return copiesOrHolds(model, registerBits(model, ff), loaded, pointer_logic_->is_reset, effort);
    });
}

std::optional<BitRoute> SyncVerifier::directStageBit(const FFEdge& edge, const FFEdge* incoming) const {
    if (!pointer_logic_ || !incoming || incoming->dest != edge.source || !edge.dest || edge.source->self_shift ||
        edge.dest->self_shift || edge.dest->overlaps || edge.indexed_read || edge.indexed_write || edge.control_only ||
        edge.bit_mapping_partial || incoming->bit_mapping_partial || incoming->bit_routes.size() != 1 ||
        !sameCaptureDomain(edge.source->domain, edge.dest->domain) ||
        sameCaptureDomain(incoming->source->domain, edge.dest->domain))
        return std::nullopt;
    const auto& input = incoming->bit_routes.front();
    if (input.control || !input.positional || input.dst_hi - input.dst_lo != 1 || !edge.source->variable ||
        !edge.dest->variable || !edge.source->variable->getType().isSimpleBitVector() ||
        !edge.dest->variable->getType().isSimpleBitVector() ||
        std::ranges::any_of(edge.bit_routes, [](auto r) { return r.control || (!r.positional && !r.broadcast); }))
        return std::nullopt;

    const bool scalar = edge.source->width == 1 && edge.dest->width == 1;
    if (scalar) {
        constexpr BitRoute bit{0, 1, 0, 1, false, true};
        if (edge.has_comb_logic || edge.bit_routes.size() != 1 || edge.bit_routes.front() != bit ||
            edge.dest->own_routes.size() != 1 || edge.dest->own_routes.front() != bit)
            return std::nullopt;
    } else if (edge.source->width <= 1 || edge.bit_routes.size() < 2)
        return std::nullopt;

    // A mixed register still needs an unconditional next-state copy.
    const auto [it, fresh] = pointer_logic_->direct_readers.try_emplace(&edge);
    if (fresh) {
        auto& budget = scalar ? pointer_logic_->holds : pointer_logic_->stages;
        it->second = pointer_logic_->prove(budget, [&](BitModel& model, Effort& effort) {
            const auto from = registerBits(model, *edge.source), to = registerBits(model, *edge.dest);
            std::vector<int> reader;
            if (std::ssize(from) != edge.source->bitSpan() || std::ssize(to) != edge.dest->bitSpan())
                return reader;
            effort.spend(from.size() + to.size());
            if (scalar) {
                if (from.size() == 1 && to.size() == 1 && from != to &&
                    model.graph.node(from[0]).kind == BitGraph::Kind::Register && !model.clocking(from[0]).problem &&
                    copiesOrHolds(model, to, {from[0]}, pointer_logic_->is_reset, effort))
                    reader.push_back(0);
                return reader;
            }
            std::unordered_map<Bit, int> index;
            for (int i = 0; i < std::ssize(from); ++i)
                if (model.graph.node(from[i]).kind == BitGraph::Kind::Register)
                    index.emplace(from[i], i);
            reader.resize(from.size(), -1);
            for (int i = 0; i < std::ssize(to); ++i) {
                if (model.graph.node(to[i]).kind != BitGraph::Kind::Register || model.clocking(to[i]).problem)
                    continue;
                if (const auto pos = index.find(model.next(to[i])); pos != index.end())
                    reader[pos->second] = i;
            }
            return reader;
        });
    }
    const int bit = input.dst_lo;
    if (bit < 0 || bit >= std::ssize(it->second) || it->second[bit] < 0)
        return std::nullopt;
    const int output = it->second[bit];
    for (const auto& r : edge.bit_routes)
        if (r.src_lo <= bit && bit < r.src_hi && r.dst_lo <= output && output < r.dst_hi &&
            (r.broadcast || bit - r.src_lo == output - r.dst_lo))
            return BitRoute{bit, bit + 1, output, output + 1, false, true};
    return std::nullopt;
}

std::vector<BitRoute> SyncVerifier::copiedBits(const FFNode& source, const FFNode& dest) {
    // The model has the fields of an unpacked struct in the other order.
    auto countsAlike = [](const FFNode& ff) {
        const auto* type = ff.variable ? &ff.variable->getType() : nullptr;
        while (type && type->isUnpackedArray())
            type = type->getArrayElementType();
        return type && type->isIntegral();
    };
    if (!pointer_logic_ || !countsAlike(source) || !countsAlike(dest))
        return {};
    return pointer_logic_->prove(pointer_logic_->stages, [&](BitModel& model, Effort& effort) {
        std::vector<BitRoute> out;
        const auto from = registerBits(model, source), to = registerBits(model, dest);
        if (std::ssize(from) != source.bitSpan() || std::ssize(to) != dest.bitSpan())
            return out;
        const auto copies = copiesOf(model, from, to, effort);
        for (int i = 0; i < std::ssize(copies); ++i) {
            const int bit = copies[i];
            if (bit == -1)
                out.push_back({0, source.bitSpan(), i, i + 1, false, false});
            else if (!out.empty() && out.back().src_hi == bit && out.back().dst_hi == i)
                out.back() = {out.back().src_lo, bit + 1, out.back().dst_lo, i + 1, false, true};
            else if (bit >= 0)
                out.push_back({bit, bit + 1, i, i + 1, false, true});
        }
        return out;
    });
}

std::vector<std::pair<size_t, HoldCheck>> SyncVerifier::reviewPayloadHold(slang::ast::Compilation& compilation,
                                                                          bool collectWaveforms, size_t extraSteps,
                                                                          std::string_view directDestination,
                                                                          std::string_view focusDestination) {
    using Block = HoldQuery::Block;
    Logic logic{compilation, clock_db_};
    collectScalarCaseLevels(compilation, clock_db_, logic.scalar_levels);
    // A selected state register can describe a later mode. Keep it as a
    // leaf so the reset proof can check whether that mode starts at release.
    if (!logic.scalar_levels.empty()) {
        for (const auto& ff : ff_nodes_)
            logic.scalar_levels.erase(ff->variable);
        // Resolve aliases before folding any levels. A wire (including
        // an inverted one) can name the exact register being checked.
        // Leave those cases to the per-query endpoint and reset checks.
        try {
            BitModel raw(compilation);
            std::erase_if(logic.scalar_levels, [&](const auto& level) {
                const auto bits = raw.value(*level.first);
                return bits.size() != 1 || raw.graph.node(bits.front()).kind == BitGraph::Kind::Register;
            });
        } catch (const BitGraph::TooLarge&) {
            logic.scalar_levels.clear();
        }
        for (const auto& [signal, high] : logic.scalar_levels)
            logic.model_case_names.push_back(signal->getHierarchicalPath() + " to " + (high ? "1" : "0"));
        std::ranges::sort(logic.model_case_names);
    }
    int models = 0;
    std::unordered_map<const Block*, const FFNode*> nodes; // any flop of the block, for its clock
    for (const auto& ff : ff_nodes_)
        if (ff->block && ff->domain)
            nodes.emplace(ff->block, ff.get());
    auto nodeOf = [&](const Block& block) {
        const auto it = nodes.find(&block);
        return it == nodes.end() ? nullptr : it->second;
    };
    HoldQuery query;
    query.collect_order = hold_periodic_;
    query.max_steps = hold_max_steps_;
    query.max_depth = hold_depth_;
    query.bdd_nodes = hold_bdd_nodes_;
    std::optional<BitModel> original;
    std::map<std::string, Word> originalResets;
    std::optional<std::map<uint32_t, bool>> originalInputs;
    if (clock_db_ && !clock_db_->sgdc_case_analysis.empty()) {
        query.original_model = [&]() -> BitModel& {
            if (!original)
                original.emplace(compilation);
            return *original;
        };
        query.original_inputs = [&]() -> const std::map<uint32_t, bool>& {
            if (!originalInputs) {
                auto& raw = query.original_model();
                std::map<uint32_t, bool> levels;
                // Only external input pins can constrain the reset sequence.
                // Never assume a downstream mux output or a later register value.
                for (const auto& [path, high] : clock_db_->sgdc_case_analysis) {
                    const auto signal = resolveSignalBits(raw, compilation, path);
                    if (signal.bits.size() != 1)
                        continue;
                    const auto bit = signal.bits.front();
                    if (raw.graph.node(bit).kind == BitGraph::Kind::Input &&
                        raw.graph.leafOf(bit).symbol == signal.symbol)
                        levels.emplace(bit >> 1, high != bool(bit & 1));
                }
                originalInputs = std::move(levels);
            }
            return *originalInputs;
        };
        query.original_reset = [&](const std::string& path) -> const Word& {
            auto [it, added] = originalResets.try_emplace(path);
            if (added)
                it->second = resolveSignalBits(query.original_model(), compilation, path).bits;
            return it->second;
        };
    }
    query.collect_waveform = collectWaveforms;
    query.sync_stages = required_stages_;
    query.is_reset = [&](const ValueSymbol& input, uint32_t bit, bool level) {
        return logic.is_reset(input, bit, level);
    };
    query.is_test = [](const ValueSymbol& input, uint32_t bit) {
        return namedLikeTest(std::string(input.name) + BitModel::selectOf(input, bit));
    };
    query.is_clock = [&](const ValueSymbol& input, uint32_t bit) {
        return clock_db_ && clock_db_->domainForSignal(input.getHierarchicalPath() + BitModel::selectOf(input, bit));
    };
    if (clock_db_ && !clock_db_->sgdc_port_clocks.empty()) {
        query.local_input_clock = [&](const ValueSymbol& input, const Block& block) -> std::string {
            using namespace slang::ast;
            const auto& ports = clock_db_->sgdc_port_clocks;
            const auto it = ports.find(input.getHierarchicalPath());
            const auto* reader = nodeOf(block);
            if (it == ports.end() || !reader || !clock_db_->sameCaptureDomain(*it->second, *reader->domain))
                return {};
            // The SGDC name denotes the external port. A non-ANSI port
            // expression can give an unrelated internal signal that name.
            const auto* body = input.getParentScope()->asSymbol().as_if<InstanceBodySymbol>();
            const auto* sym = body ? body->findPort(input.name) : nullptr;
            const auto* port = sym ? sym->as_if<PortSymbol>() : nullptr;
            if (!port || port->direction != ArgumentDirection::In || port->getInternalExpr() ||
                port->internalSymbol != &input)
                return {};
            return it->second->source->origin_signal;
        };
    }
    query.same_clock = [&](const Block& a, const Block& b) {
        const auto *from = nodeOf(a), *to = nodeOf(b);
        return clock_db_ && from && to && clock_db_->sameCaptureDomain(*from->domain, *to->domain);
    };
    query.may_open_gate = [&](const Block& gated, const Block& source) {
        const auto *gate = nodeOf(gated), *root = nodeOf(source);
        if (!clock_db_ || !gate || !root || !gate->domain->source)
            return false;
        if (clock_db_->sameCaptureDomain(*gate->domain, *root->domain))
            return true;
        const auto* clock = gate->domain->source;
        return clock->declaration == ClockSource::Declaration::Inferred &&
               std::ranges::none_of(clock_db_->relationships, [&](const auto& rel) {
                   return !rel.inferred && (rel.a == clock || rel.b == clock);
               });
    };
    query.timed_roots = [&](const Block& a, const BitGraph::Leaf& left, const Block& b, const BitGraph::Leaf& right) {
        if (!clock_db_)
            return false;
        auto root = [&](const BitGraph::Leaf& pin) -> const ClockDomain* {
            if (!pin.symbol)
                return nullptr;
            return clock_db_->domainForSignal(pin.symbol->getHierarchicalPath() +
                                              BitModel::selectOf(*pin.symbol, pin.bit));
        };
        const auto *x = root(left), *y = root(right);
        const auto *from = nodeOf(a), *to = nodeOf(b);
        return !clock_db_->isAsynchronous(x, y) || (from && !clock_db_->isAsynchronous(from->domain, y)) ||
               (to && !clock_db_->isAsynchronous(x, to->domain));
    };
    query.synchronous = [&](const Block& a, const Block& b) {
        const auto *from = nodeOf(a), *to = nodeOf(b);
        return clock_db_ && from && to &&
               (clock_db_->sameGateOrigin(*from, *to) || !clock_db_->isAsynchronous(from->domain, to->domain));
    };
    auxiliary_patterns_.clear();
    if (clock_db_ && !clock_db_->sgdc_quasi_statics.empty()) {
        const auto match = [this](const ValueSymbol& sym, uint32_t bit, auto& patterns) {
            const auto path = sym.getHierarchicalPath();
            const auto select = BitModel::selectOf(sym, bit);
            const auto leaf = path + select;
            bool matched = false;
            for (const auto& pattern : clock_db_->sgdc_quasi_statics) {
                const auto colon = pattern.find(':');
                if (colon == std::string::npos) {
                    if (!WaiverManager::matchPattern(pattern, path) && !WaiverManager::matchPattern(pattern, leaf))
                        continue;
                } else {
                    // selectOf follows the RTL index direction. A scope index
                    // must never be mistaken for a packed bit selection.
                    if (!select.ends_with(']'))
                        continue;
                    const auto pos = pattern.rfind('[');
                    const auto index = leaf.rfind('[');
                    if (!WaiverManager::matchPattern(pattern.substr(0, pos), leaf.substr(0, index)))
                        continue;
                    const auto a = std::stoi(pattern.substr(pos + 1, colon - pos - 1));
                    const auto b = std::stoi(pattern.substr(colon + 1));
                    const auto lane = std::stoi(leaf.substr(index + 1));
                    if (lane < std::min(a, b) || lane > std::max(a, b))
                        continue;
                }
                patterns.insert(pattern);
                matched = true;
            }
            return matched;
        };
        query.is_quasi_static = [this, match, &query](const BitGraph& graph, const Word& payload, bool record) {
            // A partial match cannot discharge the dependency. Keep the
            // unused declarations independent of bit traversal order.
            std::unordered_set<std::string> patterns;
            for (Bit bit : payload) {
                const auto& leaf = graph.leafOf(bit);
                if (!leaf.symbol || !match(*leaf.symbol, leaf.bit, patterns))
                    return false;
            }
            if (record && !query.diagnose_direct)
                auxiliary_patterns_.merge(patterns);
            return true;
        };
    }
    const auto prepare = [&](BitModel& model, const FFNode& source, const FFNode& dest) {
        query.payload = registerBits(model, source);
        query.capture = registerBits(model, dest);
        const auto* edge = findEdge(source.hier_path, dest.hier_path);
        query.witness_edge = edge && edge->source == &source && edge->dest == &dest ? edge : nullptr;
        query.declared_resets = logic.declared_resets;
        query.case_assumptions = logic.case_assumptions;
    };
    auto search = [&](const FFNode& source, const FFNode& dest, bool retry = false) {
        HoldResult result;
        for (const auto* ff : {&source, &dest})
            if (logic.scalar_levels.contains(ff->variable) ||
                (clock_db_ && clock_db_->sgdc_case_analysis.contains(ff->hier_path))) {
                result.check.reason = "SGDC set_case_analysis fixes the endpoint " + ff->hier_path +
                                      ". Its own crossing cannot be proved under that assumption.";
                return result;
            }
        // A disabled memory port excludes this directed transfer only.
        // The other clocked writer can still change the shared storage.
        const bool memory =
            source.variable && source.variable->getType().isUnpackedArray() && source.block != dest.block;
        if (!logic.scalar_levels.empty() && memory) {
            for (const auto* port : {&source, &dest}) {
                if (const auto* request = disabledPort(*port, logic.scalar_levels)) {
                    result.check.status = HoldCheck::Status::Proven;
                    result.check.mode_masked = true;
                    result.check.reason =
                        request->getHierarchicalPath() +
                        (port == &source ? " disables this memory write port." : " disables this memory read port.") +
                        " Other ports may still change the memory.";
                    return result;
                }
            }
        }
        try {
            return logic.ask(models, [&](BitModel& model) {
                prepare(model, source, dest);
                HoldResult answer;
                if (query.payload.empty() || query.capture.empty()) {
                    const auto& path = query.payload.empty() ? source.hier_path : dest.hier_path;
                    answer.check.reason = path + " cannot be modelled: it is too wide, or not a flop.";
                } else if (query.diagnose_direct) {
                    HoldInputs scratch;
                    return searchHold(model, query, scratch);
                } else {
                    answer = searchHold(model, query, logic.inputs);
                }
                if (memory && !query.declared_resets.empty() && answer.check.status == HoldCheck::Status::Unproven) {
                    for (const auto* port : {&source, &dest}) {
                        const auto* req = portRequest(*port);
                        if (!req)
                            continue;
                        const auto bits = model.value(*req);
                        if (bits.size() != 1)
                            continue;
                        if (auto check = inactiveRequest(model, query, bits.front())) {
                            check->reason = req->getHierarchicalPath() +
                                            (port == &source ? " disables this memory write port. "
                                                             : " disables this memory read port. ") +
                                            check->reason + " Other ports may still change the memory.";
                            return HoldResult{.check = std::move(*check), .direct_copy = answer.direct_copy};
                        }
                    }
                }
                // Closing a read port can also erase other inputs of the
                // reader. Keep an independent source proof and its warning.
                if (answer.no_condition && answer.check.status == HoldCheck::Status::Proven &&
                    !logic.scalar_levels.empty() && disabledPort(dest, logic.scalar_levels)) {
                    if (auto check = sourceInvariant(model, query, logic.inputs))
                        return HoldResult{.check = std::move(*check)};
                }
                if (answer.check.status == HoldCheck::Status::Proven && !answer.caveat.empty() &&
                    !query.case_assumptions.empty() && !answer.no_condition && !answer.direct_copy) {
                    if (auto check = receiverInvariant(model, query, logic.inputs); check && check->mode_masked)
                        return HoldResult{.check = std::move(*check)};
                }
                // An unconditional copy of a single lane can still
                // have a word-level invariant under the operating mode.
                const bool directLane = answer.no_condition && !answer.direct_copy && query.payload.size() > 1;
                // A direct D input says nothing about sender stability.
                // Keep independent reset proofs even on unconditional copies.
                const bool checkReset = answer.direct_copy && !query.declared_resets.empty();
                if ((!logic.model_case_names.empty() || !logic.input_case_names.empty() ||
                     !query.case_assumptions.empty() || !query.declared_resets.empty()) &&
                    answer.check.status == HoldCheck::Status::Unproven &&
                    (!answer.no_condition || directLane || checkReset)) {
                    answer.word_probe = directLane && query.capture.size() == 1;
                    auto check = logic.checkSource(source, query, answer.check);
                    // A reachable counterexample takes priority over a receiver invariant.
                    if (!check && !answer.direct_copy && !directLane &&
                        (retry || !answer.check.step_limit || query.effort == hold_max_steps_))
                        check = receiverInvariant(model, query, logic.inputs);
                    if (check)
                        answer = HoldResult{.check = std::move(*check), .direct_copy = answer.direct_copy};
                }
                return answer;
            });
        } catch (const BitGraph::TooLarge& e) {
            result.check.reason = "The transfer cannot be searched: " + std::string(e.what()) + ".";
        } catch (const std::exception& e) {
            result.check.reason = "The search failed: " + std::string(e.what()) + ".";
        }
        return result;
    };

    // Rows that rest on the hold, and findings that a proof can clear: a capture without a
    // synchronizer, one that is used right after it, and a bus that another flop copies.
    std::vector<CrossingReport*> rows;
    for (auto& row : crossings_) {
        const bool unsafe = row.category == ViolationCategory::Violation &&
                            (row.rule == "Ac_cdc05" || (row.rule == "Ac_cdc01" && row.sync_type == SyncType::None));
        const bool copied =
            row.category == ViolationCategory::Caution && row.rule == "Ac_cdc04" && isFlopChainSync(row.sync_type);
        // A modeled synchronizer makes a structural claim only. Keep the
        // visible payload in scope, including any counterexample.
        const auto* cell =
            row.sync_type == SyncType::SyncCell && row.rule == "Ac_cdc01" ? enclosingSyncCell(row) : nullptr;
        if (row.hold_check || ((unsafe || copied || (cell && cell->rule)) && row.source_domain && row.dest_domain))
            rows.push_back(&row);
    }
    // A count, not a time, so that a verdict never depends on the machine.
    if (!rows.empty())
        query.effort = std::min(hold_max_steps_, TotalEffort / rows.size());

    const auto settle = [&](CrossingReport& row, HoldCheck check) {
        row.sync_type = SyncType::MuxSync;
        row.sync_stages.reset();
        row.rationale = "The destination loads the payload only under a condition that a synchronized request reaches, "
                        "and a search of the states of both sides finds no change of the payload close to a capture.";
        applyHoldCheck(row, std::move(check));
    };
    // Two blocks can write one register, and the path of an array inside a struct lacks its index. Once
    // two flops of a variable share a path, a row can name another element than the one that crosses.
    std::unordered_set<const ValueSymbol*> confused;
    for (const auto& ff : ff_nodes_)
        if (ff->variable && ambiguous_ff_paths_.contains(ff->hier_path))
            confused.insert(ff->variable);
    auto isNamed = [&](const std::string& path) {
        const auto it = ff_by_path_.find(path);
        return it != ff_by_path_.end() && !ambiguous_ff_paths_.contains(path) &&
               !confused.contains(it->second->variable);
    };
    // Use the existing FF index without expanding a clock cone after a failed replay.
    query.clock_driver = [&](const ValueSymbol& signal, uint32_t bit) -> const FFNode* {
        const auto path = signal.getHierarchicalPath();
        const auto selected = path + BitModel::selectOf(signal, bit);
        const auto& key = ff_by_path_.contains(selected) ? selected : path;
        if (!isNamed(key))
            return nullptr;
        const auto* ff = ff_by_path_.at(key);
        return ff->variable == &signal ? ff : nullptr;
    };
    // Defer committing the first diagnostic. Retrying a row that already
    // owns a hold result would incorrectly treat it as a claimed synchronizer.
    struct Pending {
        CrossingReport* row;
        HoldResult first;
    };
    std::vector<Pending> pending;
    struct Recheck {
        CrossingReport* row;
        const FFNode *source, *dest;
        size_t effort;
        bool direct;
        std::string order;
    };
    std::vector<Recheck> rechecks;
    size_t retrySteps = 0, nextPass = 0, reserve = 0;
    auto matchesFocus = [&](const CrossingReport& row) {
        return focusDestination.empty() || row.dest_signal == focusDestination;
    };
    std::shared_ptr<const HoldCheck::FocusedRetry> focused;
    for (size_t i = 0; i < rows.size() + pending.size(); ++i) {
        const bool retry = i >= rows.size();
        if (i == rows.size()) {
            const auto plan = holdRetryEffort(rows.size(), pending.size(), hold_max_steps_);
            retrySteps = plan.steps;
            reserve = plan.reserve;
            nextPass = i + (retrySteps ? pending.size() : 0);
        }
        // Freeze a share only after the preceding pass is complete.
        // Any user-supplied budget is independent of the default reserve.
        if (retry && i == nextPass && reserve) {
            const auto left = rows.size() + pending.size() - i;
            retrySteps = holdExtraEffort(reserve, left, query.effort, hold_max_steps_);
            reserve = 0;
            if (retrySteps)
                nextPass += left;
        }
        if (retry && i == nextPass) {
            // Only the optional pass is targeted. Earlier retries must
            // retain the same allowance even at unrelated receivers.
            auto count = rows.size() + pending.size() - i;
            if (!focusDestination.empty())
                count = std::ranges::count_if(std::span(pending).last(count),
                                              [&](const Pending& p) { return matchesFocus(*p.row); });
            retrySteps = holdExtraEffort(extraSteps, count, query.effort, hold_max_steps_);
            if (!focusDestination.empty() && retrySteps)
                focused = std::make_shared<HoldCheck::FocusedRetry>(query.effort, retrySteps, count);
        }
        auto& row = retry ? *pending[i - rows.size()].row : *rows[i];
        const bool claimed = row.hold_check.has_value();
        query.classify_direct = !claimed;
        const auto source = ff_by_path_.find(row.source_signal), dest = ff_by_path_.find(row.dest_signal);
        const bool named = isNamed(row.source_signal) && isNamed(row.dest_signal);
        if (!named && !claimed)
            continue;
        HoldResult result;
        if (retry) {
            result = std::move(pending[i - rows.size()].first);
            if (retrySteps && (i < nextPass || matchesFocus(row))) {
                query.effort = retrySteps;
                auto next = search(*source->second, *dest->second, true);
                if ((reserve || extraSteps) && i < nextPass && next.check.status == HoldCheck::Status::Unproven &&
                    next.check.step_limit) {
                    pending.push_back({&row, std::move(next)});
                    continue;
                }
                if (next.check.status != HoldCheck::Status::Unproven || next.check.step_limit ||
                    next.check.clock_replay || next.check.settled_data_independent)
                    result = std::move(next);
                else if (const auto& stop = next.check.resource_limit) {
                    // Keep the earlier attempt's evidence, but explain why more steps did not settle the row.
                    const std::string_view kind = stop->kind;
                    const auto* units = kind == "bdd_nodes" ? "BDD nodes" : kind == "depth" ? "rounds" : "variables";
                    result.check.reason =
                        "The data-hold retry reached the limit of " + std::to_string(stop->limit) + " " + units +
                        " during " + stop->phase + ". The earlier attempt needed more than " +
                        std::to_string(result.check.step_limit->budget) + " steps. " + next.check.reason;
                    result.check.resource_limit = std::move(next.check.resource_limit);
                }
                if (focused)
                    result.check.focused_retry = focused;
            }
        } else if (named) {
            result = search(*source->second, *dest->second);
            if (query.effort < hold_max_steps_ && result.check.status == HoldCheck::Status::Unproven &&
                result.check.step_limit && !result.no_condition) {
                pending.push_back({&row, std::move(result)});
                continue;
            }
        } else {
            result.check.reason = "Several always blocks drive one of the registers.";
        }
        result.check.reason += result.caveat;
        const auto status = result.check.status;
        // Only the final diagnostic needs lane names. A retry with no
        // allocated steps may have left query pointing at another pair.
        const bool selected = result.word_probe && row.rule == "Ac_cdc04" && isFlopChainSync(row.sync_type);
        if (status == HoldCheck::Status::Unproven && named && (!result.no_condition || selected) && logic.model) {
            try {
                HoldQuery lanes;
                lanes.payload = registerBits(*logic.model, *source->second);
                lanes.capture = registerBits(*logic.model, *dest->second);
                result.check.copy_lanes = captureCopies(*logic.model, lanes);
            } catch (const std::exception&) {
                // Optional evidence must not displace the original stop.
            }
        }
        // The source proof stays in scope when it fails. Diagnostic
        // lane extraction is optional and cannot decide coverage.
        if (selected && status == HoldCheck::Status::Unproven) {
            result.check.reason += " Retention of the source word remains unproven.";
            row.hold_check = std::move(result.check);
            continue;
        }
        // Scalar modes simplify the graph before the search. Even early
        // exclusions and retries must carry the model's operating conditions.
        if (status != HoldCheck::Status::Unproven || result.check.settled_data_independent)
            for (const auto* names : {&logic.model_case_names, &logic.input_case_names})
                for (const auto& name : *names)
                    result.check.assumptions.push_back("SGDC set_case_analysis fixes " + name + ".");
        if (hold_periodic_ && named && status == HoldCheck::Status::Violated)
            rechecks.push_back(
                {&row, source->second, dest->second, query.effort, !claimed, std::move(result.edge_order)});
        if (!result.check.invariant_bits.empty() || result.check.completion_invariant ||
            result.check.settled_invariant || result.check.source_invariant || result.check.reset_invariant ||
            result.check.reset_held || result.check.reset_masked || result.check.receiver_invariant ||
            result.check.mode_masked) {
            // A stable source or a closed gate cannot establish a synchronizer or remove a structural warning.
            row.direct_capture = result.direct_copy;
            row.hold_check = std::move(result.check);
            continue;
        }
        const auto reason = result.check.reason;
        if (status == HoldCheck::Status::Proven && result.no_condition) {
            row.sync_type = SyncType::None;
            row.sync_stages.reset();
            // A retry may have reused a pending result. Resolve the edge for this row.
            const auto* edge = named ? findEdge(row.source_signal, row.dest_signal) : nullptr;
            if (result.masked) {
                result.check.path_exclusion = "guard_blocked";
                row.rationale = "For every receiver state, the logic blocks all paths from this payload to the data "
                                "inputs, even when copies of the payload arrive separately.";
                row.recommendation = reason + " Check other crossings and physical timing separately.";
            } else if (edge && edge->source == source->second && edge->dest == dest->second &&
                       !edge->bit_mapping_partial && !edge->bit_mapping_missing && !edge->bit_routes.empty() &&
                       std::ranges::all_of(edge->bit_routes, &BitRoute::control)) {
                result.check.path_exclusion = "control_simplified";
                row.rationale = "The graph follows a control input. Simplifying the binary model removes its path "
                                "to the receiving D input.";
                row.recommendation = reason + " Compare the selected values and check whether the control survives "
                                              "synthesis. Review arrival skew on any retained branches.";
            } else {
                result.check.path_exclusion = "no_bit_path";
                row.rationale = "The binary model finds no path from the source bits to the receiving D input "
                                "after simplification.";
                row.recommendation = reason + " Compare the written and sampled bit ranges and check any constant "
                                              "inputs against the synthesized design.";
            }
            if (!logic.model_case_names.empty() || !logic.input_case_names.empty()) {
                row.rationale += " This exclusion assumes the declared SGDC mode.";
                row.recommendation = reason + " Check the listed SGDC mode assumptions before excluding this path.";
            }
            applyHoldCheck(row, std::move(result.check));
            continue;
        }
        if (claimed) {
            if (status == HoldCheck::Status::Proven) {
                settle(row, std::move(result.check));
                row.recommendation += (row.recommendation.ends_with('.') ? " " : ". ") + reason;
                continue;
            }
            applyHoldCheck(row, std::move(result.check));
            std::string text = "[Ac_cdc15] ";
            const auto from = row.source_domain->source->period_ns, to = row.dest_domain->source->period_ns;
            // An enable launched with the payload is acted on within this many receiving periods.
            // 1.3 * 3 is a little more than 3.9.
            if (result.every_edge && from && to && *from < *to * (required_stages_ + 1) * (1 - 1e-9)) {
                row.category = ViolationCategory::Violation;
                row.severity = Severity::High;
                row.id = "VIOLATION-" + std::to_string(++violation_counter_);
                text += "The payload changes at every edge of its clock, whatever the inputs do. ";
            }
            if (status == HoldCheck::Status::Unproven)
                text += "Data-hold is not verified. " + reason;
            else if (status == HoldCheck::Status::Conditional)
                text += reason + " Check the power-up, reset and first transfer conditions.";
            else
                text += reason + " Keep the payload unchanged until the synchronized acknowledge returns.";
            row.recommendation = text + " " + row.recommendation;
            continue;
        }
        row.direct_capture = result.direct_copy;
        if (row.sync_type == SyncType::SyncCell && !result.no_condition) {
            if (status == HoldCheck::Status::Violated) {
                row.category = ViolationCategory::Violation;
                row.id = "VIOLATION-" + std::to_string(++violation_counter_);
                row.severity = Severity::High;
                row.recommendation = reason + " Check data-hold independently of the declared synchronizer.";
            }
            row.hold_check = std::move(result.check);
            continue;
        }
        if (result.no_condition)
            continue;
        if (status == HoldCheck::Status::Proven && result.caveat.empty()) {
            settle(row, std::move(result.check));
            const auto note = row.recommendation.find("[Ac_cdc11]");
            row.recommendation = "MUX synchronizer proven: " + reason +
                                 (note == std::string::npos ? "" : " " + row.recommendation.substr(note));
            continue;
        }
        row.hold_check = std::move(result.check);
    }

    // Finish every ordinary retry before a diagnostic can grow the graph.
    // Let Logic::ask discard a partial model on failure, just as in the main pass.
    // Hundreds of already proven paths should not dilute the optional
    // diagnostic budget. Redistribute one bounded retry across step stops.
    const auto periodic = [&](const Recheck& item, size_t effort) {
        query.effort = effort;
        query.classify_direct = item.direct;
        try {
            return logic.ask(models, [&](BitModel& model) {
                prepare(model, *item.source, *item.dest);
                auto p = std::make_shared<HoldCheck::Periodic>();
                reviewPeriodic(*p, model, query, *item.source, *item.dest, item.order, clock_db_);
                if (p->original_order_possible)
                    for (const auto* names : {&logic.model_case_names, &logic.input_case_names})
                        for (const auto& name : *names)
                            p->assumptions.push_back("SGDC set_case_analysis fixes " + name + ".");
                return p;
            });
        } catch (const std::exception& e) {
            auto p = std::make_shared<HoldCheck::Periodic>();
            p->status = "unproven";
            p->original_edges = item.order;
            p->reason = e.what();
            return p;
        }
    };
    const auto recheck = [&](const Recheck& item, size_t effort) {
        auto& hold = item.row->hold_check;
        if (hold && hold->status == HoldCheck::Status::Violated)
            hold->periodic = periodic(item, effort);
    };
    if (!rechecks.empty()) {
        const auto share = std::min(hold_max_steps_, TotalEffort / rechecks.size());
        std::vector<const Recheck*> limited;
        for (const auto& item : rechecks) {
            recheck(item, std::max(share, item.effort));
            const auto& hold = item.row->hold_check;
            if (hold && hold->periodic && hold->periodic->step_limit)
                limited.push_back(&item);
        }
        for (const auto* item : limited)
            if (const auto more =
                    holdExtraEffort(TotalEffort, limited.size(), std::max(share, item->effort), hold_max_steps_))
                recheck(*item, more);
    }

    if (directDestination.empty())
        return {};
    // One exact destination can have several launch words. Share a separate
    // bounded allowance across them, after all ordinary checks and retries.
    std::erase_if(rows, [&](const auto* row) {
        return row->dest_signal != directDestination || row->hold_check || !row->direct_capture ||
               row->category != ViolationCategory::Caution || row->rule != "Ac_cdc04" ||
               !isFlopChainSync(row->sync_type) || !isNamed(row->source_signal) || !isNamed(row->dest_signal);
    });
    if (rows.empty())
        return {};
    models = 0;
    query.effort = hold_max_steps_ / rows.size();
    query.classify_direct = query.diagnose_direct = query.collect_order = true;
    std::vector<std::pair<size_t, HoldCheck>> diagnostics;
    for (auto* row : rows) {
        const auto* source = ff_by_path_.at(row->source_signal);
        const auto* dest = ff_by_path_.at(row->dest_signal);
        auto result = search(*source, *dest);
        auto& check = result.check;
        for (const auto* names : {&logic.model_case_names, &logic.input_case_names})
            for (const auto& name : *names)
                check.assumptions.push_back("SGDC set_case_analysis fixes " + name + ".");
        const std::string scope = "Direct capture diagnostic. ";
        check.direct_diagnostic = true;
        check.reason = scope + check.reason + result.caveat;
        if (hold_periodic_ && check.status == HoldCheck::Status::Violated) {
            check.periodic =
                periodic({row, source, dest, query.effort, true, std::move(result.edge_order)}, query.effort);
            check.periodic->reason = scope + check.periodic->reason;
        }
        diagnostics.emplace_back(row - crossings_.data(), std::move(check));
    }
    return diagnostics;
}

} // namespace sv_cdccheck
