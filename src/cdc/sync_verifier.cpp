#include "sv-cdccheck/sync_verifier.h"
#include "sv-cdccheck/clock_tree.h"

#include "slang/ast/EvalContext.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/types/Type.h"

#include <algorithm>
#include <array>
#include <functional>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <cstdint>
#include <cctype>
#include <utility>

namespace sv_cdccheck {

namespace {

using AliasPredecessors = std::unordered_map<std::string, std::vector<std::pair<std::string, bool>>>;

struct ResolvedFFDriver {
    const FFNode* ff;
    bool inverted;
};

AliasPredecessors buildAliasPredecessors(const ClockDatabase& clock_db, bool includeResetInversions = false,
                                         bool includeResetSelectedAliases = true) {
    AliasPredecessors predecessors;
    for (const auto& [source, destinations] : clock_db.directed_aliases) {
        for (const auto& dest : destinations)
            predecessors[dest].emplace_back(source, false);
    }
    if (includeResetInversions) {
        for (const auto& [source, destinations] : clock_db.reset_inversions) {
            if (!includeResetSelectedAliases && source.ends_with(']'))
                continue;
            for (const auto& dest : destinations)
                predecessors[dest].emplace_back(source, true);
        }
        if (includeResetSelectedAliases) {
            for (const auto& [source, destinations] : clock_db.reset_selected_aliases) {
                for (const auto& dest : destinations)
                    predecessors[dest].emplace_back(source, false);
            }
        }
    }
    return predecessors;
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

struct ResetBit {
    std::string path;
    unsigned offset;
    const FFNode* ff = nullptr;
    std::optional<std::pair<std::string, unsigned>> copied_data;
};

bool overlap(const ResetBit& lhs, const ResetBit& rhs) {
    if (lhs.path == rhs.path)
        return lhs.offset == rhs.offset ||
               (lhs.ff && lhs.ff->reset_decode_update && lhs.ff->reset_decode_update->lockstep);
    // A shared data bit sampled on the same clock does not establish two
    // independently varying values.
    return lhs.copied_data && lhs.copied_data == rhs.copied_data && lhs.ff->domain == rhs.ff->domain;
}

// A read-once Boolean expression is sensitive to every remaining leaf after
// folding constants. Reject overlapping leaves instead of guessing whether
// repeated or reconvergent terms cancel, absorb, or act independently.
struct ResetBitSupport {
    bool constant = false;
    std::vector<ResetBit> reads;
};
using ResetSupport = std::optional<ResetBitSupport>;
enum class ResetGate { And, Or, Xor };

ResetSupport invert(ResetSupport value) {
    if (value)
        value->constant = !value->constant;
    return value;
}

ResetSupport combine(ResetGate gate, ResetSupport a, ResetSupport b) {
    const bool controlling = gate == ResetGate::Or;
    const auto isControlling = [&](const ResetSupport& value) {
        return gate != ResetGate::Xor && value && value->reads.empty() && value->constant == controlling;
    };
    if (isControlling(a) || isControlling(b))
        return ResetBitSupport{controlling, {}};
    if (!a || !b)
        return std::nullopt;
    if (!b->reads.empty() && a->reads.empty())
        std::swap(a, b);
    if (b->reads.empty()) {
        if (gate == ResetGate::Xor)
            return b->constant ? invert(std::move(a)) : std::move(a);
        return a;
    }
    for (const auto& rhs : b->reads) {
        if (std::any_of(a->reads.begin(), a->reads.end(), [&](const ResetBit& lhs) { return overlap(lhs, rhs); }))
            return std::nullopt;
    }
    a->reads.insert(a->reads.end(), std::make_move_iterator(b->reads.begin()), std::make_move_iterator(b->reads.end()));
    return a;
}

std::string resetOperandPath(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    if (expr.kind == ExpressionKind::NamedValue || expr.kind == ExpressionKind::HierarchicalValue)
        return expr.as<ValueExpressionBase>().symbol.getHierarchicalPath();
    if (const auto* member = expr.as_if<MemberAccessExpression>()) {
        auto base = resetOperandPath(member->value());
        if (!base.empty())
            return base + "." + std::string(member->member.name);
    }
    return {};
}

class ResetDecode {
public:
    ResetDecode(const ClockDatabase& db, const AliasPredecessors& aliases,
                const std::unordered_map<std::string, const FFNode*>& flops)
        : db(db), aliases(aliases), flops(flops) {}

    std::vector<ResetBit> changingBits(const std::string& path) {
        budget = 4096;
        auto support = readSignal(path, 0);
        if (!support)
            return {};
        std::erase_if(support->reads, [](const ResetBit& bit) { return !bit.ff; });
        return std::move(support->reads);
    }

private:
    const ClockDatabase& db;
    const AliasPredecessors& aliases;
    const std::unordered_map<std::string, const FFNode*>& flops;
    std::unordered_set<std::string> active;
    unsigned budget = 0;

    ResetSupport readDriver(const ResetDriverExpression& driver, unsigned offset) {
        if (!driver.rhs)
            return std::nullopt;
        slang::ast::EvalContext context(*driver.owner);
        return readBit(*driver.rhs, offset, context);
    }

    ResetSupport readSignal(const std::string& path, unsigned offset) {
        if (active.size() >= 64 || !active.insert(path).second)
            return std::nullopt;
        const auto pop = slang::ScopeGuard([&] { active.erase(path); });
        const auto ff = flops.find(path);
        const auto alias = aliases.find(path);
        const auto expr = db.reset_driver_exprs.find(path);
        if (ff != flops.end()) {
            const auto* node = ff->second;
            if (!node || offset >= static_cast<unsigned>(node->width) || alias != aliases.end() ||
                expr != db.reset_driver_exprs.end())
                return std::nullopt;
            ResetBit bit{path, offset, node, std::nullopt};
            if (node->reset_decode_update && offset >= node->reset_decode_update->first_changing_bit)
                return ResetBitSupport{false, {std::move(bit)}};
            const auto load = readDriver(node->reset_decode_load, offset);
            if (load && !load->reads.empty()) {
                if (load->reads.size() == 1)
                    bit.copied_data.emplace(load->reads.front().path, load->reads.front().offset);
                return ResetBitSupport{false, {std::move(bit)}};
            }
        } else if (expr != db.reset_driver_exprs.end()) {
            if (alias == aliases.end())
                return readDriver(expr->second, offset);
        } else if (alias != aliases.end()) {
            const auto& sources = alias->second;
            if (std::all_of(sources.begin(), sources.end(),
                            [&](const auto& edge) { return edge == sources.front(); })) {
                const auto& [source, inverted] = sources.front();
                auto value = readSignal(source, offset);
                return inverted ? invert(std::move(value)) : std::move(value);
            }
        } else if (db.top_input_ports.contains(path)) {
            return ResetBitSupport{false, {{path, offset, nullptr, std::nullopt}}};
        }
        return std::nullopt;
    }

    ResetSupport reduce(ResetGate gate, const slang::ast::Expression& lhs, slang::ast::EvalContext& context,
                        const slang::ast::Expression* rhs = nullptr) {
        const auto width = lhs.type->getBitWidth();
        if (!width || (rhs && rhs->type->getBitWidth() != width))
            return std::nullopt;
        ResetSupport value = ResetBitSupport{gate == ResetGate::And, {}};
        for (unsigned bit = 0; bit < width && value; ++bit) {
            auto term = readBit(lhs, bit, context);
            if (rhs)
                term = combine(ResetGate::Xor, std::move(term), readBit(*rhs, bit, context));
            value = combine(gate, std::move(value), std::move(term));
        }
        return value;
    }

    ResetSupport readBit(const slang::ast::Expression& expr, unsigned offset, slang::ast::EvalContext& context) {
        using namespace slang::ast;
        if (!budget || !expr.type->isIntegral() || offset >= expr.type->getBitWidth())
            return std::nullopt;
        --budget;
        const auto constant = expr.eval(context);
        if (constant.isInteger()) {
            const auto bit = constant.integer()[offset];
            if (!bit.isUnknown())
                return ResetBitSupport{bool(bit), {}};
            return std::nullopt;
        }
        if (const auto* conversion = expr.as_if<ConversionExpression>()) {
            const auto& operand = conversion->operand();
            if (!operand.type->isIntegral())
                return std::nullopt;
            const auto width = operand.type->getBitWidth();
            if (offset < width)
                return readBit(operand, offset, context);
            if (!operand.type->isSigned())
                return ResetBitSupport{};
            return std::nullopt;
        }
        if (const auto* element = expr.as_if<ElementSelectExpression>()) {
            const auto& base = element->value();
            const auto index = element->selector().eval(context);
            if (expr.type->getBitWidth() != 1 || !base.type->isIntegral() || !base.type->hasFixedRange() ||
                !index.isInteger())
                return std::nullopt;
            const auto point = index.integer().as<int32_t>();
            const auto range = base.type->getFixedRange();
            if (point && range.containsPoint(*point))
                return readBit(base, range.translateIndex(*point), context);
            return std::nullopt;
        }
        if (const auto* range = expr.as_if<RangeSelectExpression>()) {
            const auto& base = range->value();
            const auto right = range->right().eval(context);
            if (range->getSelectionKind() != RangeSelectionKind::Simple || !base.type->isIntegral() ||
                !base.type->hasFixedRange() || !right.isInteger())
                return std::nullopt;
            const auto point = right.integer().as<int32_t>();
            const auto bounds = base.type->getFixedRange();
            if (bounds.fullWidth() == base.type->getBitWidth() && point && bounds.containsPoint(*point))
                return readBit(base, bounds.translateIndex(*point) + offset, context);
            return std::nullopt;
        }
        if (const auto* unary = expr.as_if<UnaryExpression>()) {
            const auto& operand = unary->operand();
            using Op = UnaryOperator;
            switch (unary->op) {
            case Op::BitwiseNot:
                return invert(readBit(operand, offset, context));
            case Op::BitwiseAnd:
                return reduce(ResetGate::And, operand, context);
            case Op::BitwiseNand:
                return invert(reduce(ResetGate::And, operand, context));
            case Op::BitwiseOr:
                return reduce(ResetGate::Or, operand, context);
            case Op::LogicalNot:
            case Op::BitwiseNor:
                return invert(reduce(ResetGate::Or, operand, context));
            case Op::BitwiseXor:
                return reduce(ResetGate::Xor, operand, context);
            case Op::BitwiseXnor:
                return invert(reduce(ResetGate::Xor, operand, context));
            default:
                return std::nullopt;
            }
        }
        if (const auto* binary = expr.as_if<BinaryExpression>()) {
            const auto& lhs = binary->left();
            const auto& rhs = binary->right();
            const auto bitwise = [&](ResetGate gate) {
                return combine(gate, readBit(lhs, offset, context), readBit(rhs, offset, context));
            };
            using Op = BinaryOperator;
            switch (binary->op) {
            case Op::BinaryAnd:
                return bitwise(ResetGate::And);
            case Op::BinaryOr:
                return bitwise(ResetGate::Or);
            case Op::BinaryXor:
                return bitwise(ResetGate::Xor);
            case Op::BinaryXnor:
                return invert(bitwise(ResetGate::Xor));
            case Op::LogicalAnd:
            case Op::LogicalOr:
                return combine(binary->op == Op::LogicalAnd ? ResetGate::And : ResetGate::Or,
                               reduce(ResetGate::Or, lhs, context), reduce(ResetGate::Or, rhs, context));
            case Op::Equality:
            case Op::CaseEquality:
                return invert(reduce(ResetGate::Or, lhs, context, &rhs));
            case Op::Inequality:
            case Op::CaseInequality:
                return reduce(ResetGate::Or, lhs, context, &rhs);
            default:
                return std::nullopt;
            }
        }
        const auto path = resetOperandPath(expr);
        return path.empty() ? std::nullopt : readSignal(path, offset);
    }
};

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
    return (fanin.size() == 1 && ff->fanin_populated) ||
           (fanin.empty() && !ff->fanin_populated);
}

const FFNode* SyncVerifier::findNextFF(const FFNode* ff) const {
    // Find an FF in the same domain that is directly fed by this FF
    // with no combinational logic in between (sync chain characteristic).
    auto it = edges_from_.find(ff);
    if (it == edges_from_.end()) return nullptr;

    // Invariant trusted by this loop:
    //   1. `!edge->has_comb_logic` rules out any combinational gate
    //      between source and dest -- direct flop-to-flop only.
    //   2. The FFEdge was built by ConnectivityBuilder via the
    //      port-aware resolveToFFs walker, which threads through
    //      port_map / wire_map / parent_port_chain to verify the
    //      structural path before emitting an edge.
    //   3. `fanin.size() == 1` ensures the dest FF references exactly
    //      one signal in its always_ff body. An EMPTY fanin is only
    //      acceptable when `fanin_populated == false` (library-cell
    //      stub or opaque body where no walk happened) -- if the
    //      walk DID run and still produced empty (e.g., the only
    //      assignment was `q <= ParamReset` and got filtered out),
    //      the FF has no runtime input and must NOT pose as a sync
    //      stage. (Code-reviewer Round 8 Finding #3.)
    // Together (1)+(2)+(3) are sufficient to classify the edge as a
    // single sync stage, even when source_leaf differs from fanin[0]
    // (the cross-instance case where dest reads its local port `d_i`
    // while source's leaf is the upstream instance's `q_o`).
    for (auto* edge : it->second) {
        if (edge->dest &&
            edge->dest->domain == ff->domain &&
            !edge->has_comb_logic &&
            isSingleSourceFF(edge->dest)) {
            return edge->dest;
        }
    }
    return nullptr;
}

SyncType SyncVerifier::detectSyncPattern(const FFNode* dest_ff) const {
    if (!dest_ff) return SyncType::None;

    // Check for 2-FF synchronizer:
    // dest_ff (first sync stage) -> next_ff (second sync stage)
    // Both must be in the same domain with direct FF-to-FF connection
    const FFNode* second = findNextFF(dest_ff);
    if (second) {
        // 2-FF detected! Check for 3-FF
        const FFNode* third = findNextFF(second);
        if (third) return SyncType::ThreeFF;
        return SyncType::TwoFF;
    }

    // Shift-register-style synchronizer (single multi-bit register that
    // performs the chain internally), as used by
    // pulp-platform/common_cells/src/sync.sv:
    //
    //   logic [STAGES-1:0] reg_q;
    //   always_ff @(posedge clk_i, negedge rst_ni)
    //     if (!rst_ni) reg_q <= '0;
    //     else         reg_q <= {reg_q[STAGES-2:0], serial_i};
    //
    // In our connectivity graph this manifests as a single FFNode whose
    // fanin_signals include its own leaf name (the self-shift). Without
    // this branch we miss the sync recognition and over-report VIOLATION
    // on every cdc_fifo_gray-style design that wraps the chain inside
    // sync.sv.
    // Round 35 US-35F: tighten self-shift TwoFF heuristic. A 1-bit FF
    // cannot host a multi-stage shift register, so width >= 2 is a
    // necessary structural condition. Additionally require fanin to
    // be EXACTLY {self_leaf, one external} (size 2) so that the
    // pattern is plausibly `q <= {q[N-2:0], external}`. Single-fanin
    // (`q <= q`, latch-like keep) and multi-source (`q <= q | a | b`)
    // shapes are rejected. This still leaves an XOR-feedback false
    // positive (`q <= q ^ data` has the same fanin signature as a
    // shift register), but downstream detectMuxSyncPattern catches
    // most of those by reclassifying to MuxSync; the structural
    // guard added here at least prevents the 1-bit and >2-fanin
    // cases from masquerading as TwoFF.
    if (dest_ff->width >= 2 && dest_ff->fanin_signals.size() == 2) {
        std::string dest_leaf = dest_ff->hier_path;
        auto dot_pos = dest_leaf.rfind('.');
        if (dot_pos != std::string::npos)
            dest_leaf = dest_leaf.substr(dot_pos + 1);

        bool self_shift = false;
        for (auto& sig : dest_ff->fanin_signals) {
            if (sig == dest_leaf) {
                self_shift = true;
                break;
            }
        }
        if (self_shift)
            return SyncType::TwoFF;
    }

    return SyncType::None;
}

const FFEdge* SyncVerifier::findEdge(const std::string& source_signal,
                                      const std::string& dest_signal) const {
    // Use ff_by_path_ to find the source FFNode, then edges_from_ for its edges
    auto ff_it = ff_by_path_.find(source_signal);
    if (ff_it == ff_by_path_.end()) return nullptr;

    auto edge_it = edges_from_.find(ff_it->second);
    if (edge_it == edges_from_.end()) return nullptr;

    for (auto* edge : edge_it->second) {
        if (edge->dest && edge->dest->hier_path == dest_signal) {
            return edge;
        }
    }
    return nullptr;
}

void SyncVerifier::detectReconvergence() {
    // Group crossings by (source_domain, dest_domain) pair
    // Key: source_domain_name + "|" + dest_domain_name
    std::unordered_map<std::string, std::vector<size_t>> domain_pair_crossings;

    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!c.source_domain || !c.dest_domain) continue;

        std::string key = c.source_domain->canonical_name + "|" +
                          c.dest_domain->canonical_name;
        domain_pair_crossings[key].push_back(i);
    }

    // For any pair with 2+ crossings, flag reconvergence
    for (auto& [key, indices] : domain_pair_crossings) {
        if (indices.size() < 2) continue;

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
    // Source domains merged by logic in front of each first sync stage.
    std::unordered_map<std::string, std::unordered_set<std::string>> merged_domains;
    for (const auto& crossing : crossings_) {
        const FFEdge* edge = findEdge(crossing.source_signal, crossing.dest_signal);
        if (edge && edge->has_logic && crossing.source_domain)
            merged_domains[crossing.dest_signal + "|" + edge->merge_group].insert(
                crossing.source_domain->canonical_name);
    }
    for (auto& crossing : crossings_) {
        // Find the edge for this crossing
        const FFEdge* edge = findEdge(crossing.source_signal, crossing.dest_signal);
        if (!edge) continue;

        // Gates or muxes between the source FF and the first sync stage can
        // glitch. Pure wiring (renames, constant selects, concatenations)
        // cannot, even when it passes through a continuous driver.
        if (edge->has_logic) {
            crossing.category = ViolationCategory::Caution;
            crossing.severity = Severity::Medium;
            if (crossing.id.find("CAUTION") == std::string::npos)
                crossing.id = "CAUTION-" + std::to_string(++caution_counter_);
            crossing.rule = "Ac_cdc02";
            crossing.recommendation = "[Ac_cdc02, Ac_glitch01] Combinational logic before sync FF introduces "
                "glitch risk. Drive synchronizer input directly from a source-domain FF.";
            if (merged_domains[crossing.dest_signal + "|" + edge->merge_group].size() > 1) {
                crossing.rule = "Ac_glitch02";
                crossing.recommendation =
                    "[Ac_glitch02] Signals from multiple asynchronous source domains are "
                    "merged by logic into one synchronizer. Synchronize each source separately, then combine.";
            }
        }
    }
}

void SyncVerifier::detectResetSyncIssues() {
    // A synchronized data path does not synchronize a separate async reset
    // pin. Trace that reset backwards through direct aliases and simple
    // one-bit inversions; require one FF driver and unambiguous polarity.
    // Matching only a signal's leaf name is unsound.
    const auto predecessors = clock_db_ ? buildAliasPredecessors(*clock_db_, true) : AliasPredecessors{};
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
            findUniqueFFDriver(resetPath, ff_by_path_, predecessors, ambiguous_ff_paths_,
                               clock_db_ ? &clock_db_->reset_mux_inputs : nullptr, &indexedFieldPredecessors);
        reset_driver_cache.emplace(resetPath, resolved);
        return resolved;
    };

    // Build index for existing crossings: "source|dest" -> index
    std::unordered_map<std::string, size_t> crossing_index;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        crossing_index[crossings_[i].source_signal + "|" + crossings_[i].dest_signal] = i;
    }

    for (auto& ff : ff_nodes_) {
        if (!ff->reset)
            continue;
        ff->reset->driver_ff_path.clear();
        ff->reset->source_domain.clear();
        ff->reset->driver_inverted.reset();
        const auto resolution = findResetDriver(ff->reset->hier_path);
        const FFNode* reset_source_ff = resolution ? resolution->ff : nullptr;
        if (reset_source_ff && reset_source_ff->domain) {
            ff->reset->driver_ff_path = reset_source_ff->hier_path;
            ff->reset->source_domain = reset_source_ff->domain->canonical_name;
            ff->reset->driver_inverted = resolution->inverted;
        }
        if (!ff->reset->is_async || !ff->domain || !reset_source_ff || !reset_source_ff->domain ||
            reset_source_ff->domain->isSameDomain(*ff->domain))
            continue;

        const std::string pair_key = reset_source_ff->hier_path + "|" + ff->hier_path;
        const std::string recommendation =
            "[Ac_cdc06] FF-generated async reset crosses clock domains; verify whether a destination-domain "
            "reset synchronizer protects deassertion and review timing. Use async-assert, sync-deassert where required.";
        const std::string rationale =
            "A unique FF driver reaches this asynchronous reset through a structurally resolved route "
            "(possibly an indexed bit, fixed mux choice, or one-bit inversion); a separate data synchronizer "
            "does not validate reset deassertion.";
        auto cx_it = crossing_index.find(pair_key);
        if (cx_it != crossing_index.end()) {
            auto& c = crossings_[cx_it->second];
            c.category = ViolationCategory::Caution;
            c.severity = Severity::High;
            c.id = "CAUTION-" + std::to_string(++caution_counter_);
            c.sync_type = SyncType::None;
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
            report.category = ViolationCategory::Caution;
            report.severity = Severity::High;
            report.id = "CAUTION-" + std::to_string(++caution_counter_);
            report.rule = "Ac_cdc06";
            report.recommendation = recommendation;
            report.rationale = rationale;
            crossing_index[pair_key] = crossings_.size();
            crossings_.push_back(std::move(report));
        }
    }

    if (!clock_db_ || clock_db_->reset_driver_exprs.empty())
        return;
    // Ac_cdc06 permits projecting an indexed reset back to its aggregate FF.
    // Ar_glitch01 needs the exact bit and follows the bound slice instead.
    const auto bitAliases = buildAliasPredecessors(*clock_db_, true, false);
    std::unordered_map<std::string, const FFNode*> declaredFlops;
    for (const auto& ff : ff_nodes_) {
        if (ff->declared_path.empty())
            continue;
        auto [entry, inserted] = declaredFlops.emplace(ff->declared_path, ff.get());
        if (!inserted)
            entry->second = nullptr;
    }
    ResetDecode decode(*clock_db_, bitAliases, declaredFlops);
    std::unordered_map<std::string, std::vector<ResetBit>> decodeCache;
    std::unordered_set<std::string> reportedSinks;
    for (const auto& ff : ff_nodes_) {
        const auto& path = ff->async_reset_load_path;
        if (path.empty() || !ff->domain || ff->declared_path.empty())
            continue;
        auto [entry, inserted] = decodeCache.try_emplace(path);
        if (inserted)
            entry->second = decode.changingBits(path);
        const auto& bits = entry->second;
        if (bits.size() < 2 || !reportedSinks.insert(ff->hier_path).second)
            continue;
        CrossingReport report;
        report.id = "CAUTION-" + std::to_string(++caution_counter_);
        report.category = ViolationCategory::Caution;
        report.severity = Severity::High;
        report.source_signal = path;
        report.dest_signal = ff->hier_path;
        report.dest_domain = ff->domain;
        auto* domain = bits.front().ff->domain;
        if (std::all_of(bits.begin(), bits.end(), [&](const ResetBit& bit) { return bit.ff->domain == domain; }))
            report.source_domain = domain;
        report.rule = "Ar_glitch01";
        report.recommendation = "[Ar_glitch01] Register the reset decode before it drives an asynchronous reset pin.";
        const auto describe = [](const ResetBit& bit) {
            return bit.ff->width == 1 ? bit.path : bit.path + " (bit " + std::to_string(bit.offset) + " from LSB)";
        };
        report.rationale = "The asynchronous reset depends combinationally on changing register bits " +
                           describe(bits[0]) + " and " + describe(bits[1]) + ". Their skew can pulse the reset.";
        crossings_.push_back(std::move(report));
    }
}

void SyncVerifier::analyze() {
    // Build hash indexes for O(1) lookups
    ff_by_path_.clear();
    ambiguous_ff_paths_.clear();
    for (auto& ff : ff_nodes_) {
        if (ff_by_path_.contains(ff->hier_path))
            ambiguous_ff_paths_.insert(ff->hier_path);
        ff_by_path_[ff->hier_path] = ff.get();
    }
    edges_from_.clear();
    for (auto& edge : edges_) {
        if (edge.source) {
            edges_from_[edge.source].push_back(&edge);
        }
    }

    // Phase 1: Detect sync patterns (existing)
    for (auto& crossing : crossings_) {
        // Find the dest FF node for this crossing via hash index
        const FFNode* dest_ff = nullptr;
        auto it = ff_by_path_.find(crossing.dest_signal);
        if (it != ff_by_path_.end()) {
            dest_ff = it->second;
        }

        crossing.sync_type = detectSyncPattern(dest_ff);

        // Update category based on sync detection
        if (crossing.sync_type != SyncType::None) {
            // Determine if the sync chain meets the required stages
            int stages = 0;
            if (crossing.sync_type == SyncType::TwoFF) stages = 2;
            else if (crossing.sync_type == SyncType::ThreeFF) stages = 3;
            else stages = required_stages_; // other types always qualify

            if (stages >= required_stages_) {
                crossing.category = ViolationCategory::Info;
                crossing.severity = Severity::Info;
                crossing.recommendation.clear();
                crossing.id = "INFO-" + std::to_string(++info_counter_);
            } else {
                crossing.category = ViolationCategory::Caution;
                crossing.severity = Severity::Medium;
                crossing.id = "CAUTION-" + std::to_string(++caution_counter_);
                crossing.recommendation = "Synchronizer has " +
                    std::to_string(stages) + " stages but " +
                    std::to_string(required_stages_) + " required.";
            }
        }
    }

    // Phase 2: Detect combinational logic before sync FF
    detectCombBeforeSync();

    // Phase 3: Detect reconvergence
    detectReconvergence();

    // Phase 3b: Detect wide-bus crossings without gray code or handshake.
    // A multi-bit register crossing through a plain TwoFF/ThreeFF chain
    // suffers per-bit metastability skew at the sync output -- some bits
    // resolve a cycle before others, so the receiver can momentarily see
    // intermediate values. Cummings' canonical fix is gray coding (only
    // one bit changes at a time) or single-bit handshake. Flag this as
    // Ac_cdc04 so users see the hazard. Skip when the crossing already
    // has a more specific rule (e.g., Ac_cdc02 / Ac_cdc06) and skip
    // signals that show a clear gray-coding hint (name contains "gray"
    // or "gry") so legitimate async-FIFO pointer crossings are not
    // false-flagged. The svlens GrayCode classifier requires an explicit
    // XOR-tree pattern that user code does not always expose; the name
    // heuristic is a conservative fallback.
    // Look at the leaf signal name only (chars after the last `.`); the
    // enclosing module path can legitimately contain words like "gray"
    // (e.g. fixture 15 `bus_cdc_no_gray.data_a`) and we don't want to
    // suppress the bus-CDC rule on those.
    // Round 34 CDC-1/CDC-2 fix: extend the handshake/gray naming
    // heuristic to cover modern industry idioms (AXI valid/ready,
    // generic start/done, FIFO enq/deq, push/pop) in addition to the
    // existing gray/req/ack matches. Substring-based matching is
    // preserved (existing fixtures like fixture 36 rely on "rgray"
    // matching as gray-coded). Word-boundary anchoring would reduce
    // false positives like "request_buffer"/"ack_count" but at the
    // cost of false negatives on legitimate single-letter prefixes
    // (rgray/wgray/r_gray/wq2_rgray); a separate audit is needed.
    auto looks_like_gray_or_handshake = [](const std::string& signal_path) {
        std::string leaf = signal_path;
        auto pos = leaf.rfind('.');
        if (pos != std::string::npos) {
            leaf = leaf.substr(pos + 1);
        }
        std::string lower(leaf);
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) {
                           return static_cast<char>(std::tolower(c));
                       });
        return lower.find("gray") != std::string::npos ||
               lower.find("gry") != std::string::npos ||
               lower.find("req") != std::string::npos ||
               lower.find("ack") != std::string::npos ||
               lower.find("valid") != std::string::npos ||
               lower.find("ready") != std::string::npos ||
               lower.find("start") != std::string::npos ||
               lower.find("done") != std::string::npos ||
               lower.find("enq") != std::string::npos ||
               lower.find("deq") != std::string::npos ||
               lower.find("push") != std::string::npos ||
               lower.find("pop") != std::string::npos;
    };
    for (auto& c : crossings_) {
        if (c.sync_type != SyncType::TwoFF && c.sync_type != SyncType::ThreeFF)
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01" && c.rule != "Ac_cdc03")
            continue;
        auto src_it = ff_by_path_.find(c.source_signal);
        if (src_it == ff_by_path_.end()) continue;
        if (src_it->second->width < 2) continue;
        if (looks_like_gray_or_handshake(c.source_signal)) continue;
        c.category = ViolationCategory::Caution;
        c.severity = Severity::Medium;
        c.id = "CAUTION-" + std::to_string(++caution_counter_);
        c.rule = "Ac_cdc04";
        c.recommendation = "[Ac_cdc04] Wide-bus crossing without gray code or "
            "handshake. Per-bit skew at the sync output may produce "
            "intermediate values. Consider gray coding the bus or gating "
            "with a single-bit handshake.";
    }

    // Phase 4: Detect reset synchronizer issues
    detectResetSyncIssues();

    // Phase 5: Detect advanced synchronizer patterns (upgrade TwoFF/ThreeFF)
    detectGrayCodePattern();
    detectHandshakePattern();
    detectPulseSyncPattern();
    detectMuxSyncPattern();

    // Phase 5b: Bundled data captured under a synchronized enable (MCP),
    // short pulses into slower domains, and converging synchronized domains
    detectQualifiedCrossings();
    detectSyncConvergence();
    detectFastToSlowPulse();

    // Phase 6: Detect fan-out before sync completion
    detectFanoutBeforeSync();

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

    // Phase 13: Clock setup issues [Clock_info01, Clock_info03a, Clock_info03b]
    detectClockSetupIssues();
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
    // Group synced crossings by (source_domain, dest_domain) pair
    // Key: source_domain_name + "|" + dest_domain_name
    std::unordered_map<std::string, std::vector<size_t>> domain_pair_crossings;

    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!c.source_domain || !c.dest_domain) continue;
        if (c.sync_type != SyncType::TwoFF && c.sync_type != SyncType::ThreeFF) continue;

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
                crossings_[idx].sync_type = type;
                crossings_[idx].recommendation = rec;
            }
        }
    }
}

void SyncVerifier::detectHandshakePattern() {
    // Build map: "A|B" → list of synced crossing indices
    std::unordered_map<std::string, std::vector<size_t>> pair_map;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!c.source_domain || !c.dest_domain) continue;
        if (c.sync_type != SyncType::TwoFF && c.sync_type != SyncType::ThreeFF) continue;

        std::string key = c.source_domain->canonical_name + "|" +
                          c.dest_domain->canonical_name;
        pair_map[key].push_back(i);
    }

    // For each pair A→B, check if B→A also has a synced crossing
    std::unordered_set<size_t> handshake_indices;
    for (auto& [key, indices] : pair_map) {
        auto sep = key.find('|');
        std::string dom_a = key.substr(0, sep);
        std::string dom_b = key.substr(sep + 1);
        if (dom_a == dom_b) continue;

        std::string reverse_key = dom_b + "|" + dom_a;
        auto it = pair_map.find(reverse_key);
        if (it == pair_map.end()) continue;

        // Both directions have synced crossings. Check for req/ack naming.
        bool has_req = false, has_ack = false;
        for (auto idx : indices) {
            auto& src = crossings_[idx].source_signal;
            if (src.find("req") != std::string::npos) has_req = true;
        }
        for (auto idx : it->second) {
            auto& src = crossings_[idx].source_signal;
            if (src.find("ack") != std::string::npos) has_ack = true;
        }

        if (has_req && has_ack) {
            // Strong match: req/ack naming
            for (auto idx : indices) handshake_indices.insert(idx);
            for (auto idx : it->second) handshake_indices.insert(idx);
        }
        // Removed: overly aggressive else branch that classified any
        // bidirectional synced crossing as Handshake without req/ack evidence
    }

    for (auto idx : handshake_indices) {
        crossings_[idx].sync_type = SyncType::Handshake;
        crossings_[idx].recommendation = "Handshake synchronizer detected.";
    }
}

void SyncVerifier::detectPulseSyncPattern() {
    // For each crossing with 2-FF sync, check if the sync chain output
    // feeds into a XOR/XNOR with a delayed version (detected via fanin_signals).
    for (auto& crossing : crossings_) {
        if (crossing.sync_type != SyncType::TwoFF &&
            crossing.sync_type != SyncType::ThreeFF)
            continue;

        // Find the dest FF (first sync stage) via hash index
        auto ff_it = ff_by_path_.find(crossing.dest_signal);
        if (ff_it == ff_by_path_.end()) continue;
        const FFNode* dest_ff = ff_it->second;

        // Walk the sync chain to find the last stage
        const FFNode* second = findNextFF(dest_ff);
        if (!second) continue;

        const FFNode* last_sync = second;
        const FFNode* third = findNextFF(second);
        if (third) last_sync = third;

        auto edge_it = edges_from_.find(last_sync);
        if (edge_it == edges_from_.end()) continue;

        // Build the set of chain FFs (the synced source plus its
        // delay copies). A true pulse-sync XOR edge detector reads
        // BOTH the last sync output AND a delayed copy in the same
        // always_ff body, so the candidate dest FF must have edges
        // incoming from at least TWO distinct chain FFs.
        //
        // Why not just `fanin.size() >= 2` like the earlier
        // relaxation? Because a downstream FF may have two fanin
        // signals where only ONE comes from the sync chain (e.g.,
        // `q <= synced & local_en`); that's a data merge, not a
        // pulse synchronizer, and would be silently false-classified
        // as PulseSync if we only counted dest-side fanin.
        // (Code-reviewer Round 8 Finding #1.)
        //
        // Limitation: the forward extension below walks ONE hop
        // from last_sync. Designs that tap the XOR pair through a
        // multi-hop delay register (rare, e.g. `s3 -> s4 -> XOR
        // with s4_d`) will not have the deeper delay register in
        // chain_ffs. The canonical Cummings 2008 / pulp_sync_wedge
        // pattern is one-hop and fully covered.
        std::unordered_set<const FFNode*> chain_ffs;
        chain_ffs.insert(dest_ff);
        chain_ffs.insert(second);
        if (third) chain_ffs.insert(third);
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
        std::vector<const FFNode*> frontier{last_sync};
        for (size_t depth = 0; depth < MAX_DEPTH && !frontier.empty(); ++depth) {
            std::vector<const FFNode*> next_frontier;
            for (auto* node : frontier) {
                auto fe_it = edges_from_.find(node);
                if (fe_it == edges_from_.end()) continue;
                for (auto* fwd_edge : fe_it->second) {
                    if (!fwd_edge->dest) continue;
                    if (fwd_edge->dest->domain != last_sync->domain) continue;
                    if (fwd_edge->has_comb_logic) continue;
                    if (!isSingleSourceFF(fwd_edge->dest)) continue;
                    if (chain_ffs.insert(fwd_edge->dest).second)
                        next_frontier.push_back(fwd_edge->dest);
                }
            }
            frontier = std::move(next_frontier);
        }

        // Collect candidate XOR-consumer FFs: any same-domain FF
        // with fanin.size() >= 2 reachable from ANY chain FF (not
        // just last_sync). For deep chains where the XOR taps live
        // multiple hops downstream, the consumer's incoming edge
        // comes from `s4`/`s4_d` -- not from the original last_sync.
        std::unordered_set<const FFNode*> candidates;
        for (auto* chain_ff : chain_ffs) {
            auto ce_it = edges_from_.find(chain_ff);
            if (ce_it == edges_from_.end()) continue;
            for (auto* ce : ce_it->second) {
                if (!ce->dest) continue;
                if (ce->dest->domain != last_sync->domain) continue;
                if (ce->dest->fanin_signals.size() < 2) continue;
                candidates.insert(ce->dest);
            }
        }
        for (auto* candidate : candidates) {
            // Count distinct chain FFs that have a direct edge to
            // this candidate. Require >= 2 for the XOR pair
            // signature.
            size_t chain_inputs = 0;
            for (auto* chain_ff : chain_ffs) {
                auto ce_it = edges_from_.find(chain_ff);
                if (ce_it == edges_from_.end()) continue;
                for (auto* ce : ce_it->second) {
                    if (ce->dest == candidate) { ++chain_inputs; break; }
                }
            }
            if (chain_inputs < 2) continue;
            crossing.sync_type = SyncType::PulseSync;
            crossing.recommendation = "Pulse synchronizer detected.";
            break;
        }
    }
}

void SyncVerifier::detectMuxSyncPattern() {
    // Build a set of synced source signals per dest domain for quick lookup.
    // Key: "source_leaf|dest_domain_name"
    std::unordered_set<std::string> synced_sources;
    for (auto& c : crossings_) {
        if (c.sync_type == SyncType::TwoFF || c.sync_type == SyncType::ThreeFF) {
            if (c.dest_domain) {
                std::string src_leaf = c.source_signal;
                auto dot = src_leaf.rfind('.');
                if (dot != std::string::npos)
                    src_leaf = src_leaf.substr(dot + 1);
                synced_sources.insert(src_leaf + "|" +
                                      c.dest_domain->canonical_name);
            }
        }
    }

    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (c.sync_type != SyncType::TwoFF && c.sync_type != SyncType::ThreeFF)
            continue;
        if (!c.dest_domain) continue;

        // Find the dest FF
        auto ff_it = ff_by_path_.find(c.dest_signal);
        if (ff_it == ff_by_path_.end()) continue;
        const FFNode* dest_ff = ff_it->second;

        // MUX sync heuristic: dest FF has 2+ fanin signals AND one of those
        // fanin signals appears as a synced source in another crossing to the
        // same dest domain.
        if (dest_ff->fanin_signals.size() < 2) continue;

        bool has_synced_fanin = false;
        for (auto& fanin : dest_ff->fanin_signals) {
            std::string key = fanin + "|" + c.dest_domain->canonical_name;
            if (synced_sources.count(key)) {
                has_synced_fanin = true;
                break;
            }
        }

        if (has_synced_fanin) {
            c.sync_type = SyncType::MuxSync;
            c.recommendation = "MUX synchronizer detected: select controlled by synced signal.";
        }
    }
}

void SyncVerifier::detectFanoutBeforeSync() {
    for (auto& crossing : crossings_) {
        if (crossing.sync_type != SyncType::TwoFF &&
            crossing.sync_type != SyncType::ThreeFF)
            continue;

        // Find the first sync FF via hash index
        auto ff_it = ff_by_path_.find(crossing.dest_signal);
        if (ff_it == ff_by_path_.end()) continue;
        const FFNode* first_sync = ff_it->second;

        // Check if the first sync FF's output feeds any FF other than
        // the second sync stage
        int fanout_count = 0;
        auto edge_it = edges_from_.find(first_sync);
        if (edge_it != edges_from_.end()) {
            for (auto* edge : edge_it->second) {
                if (edge->dest) {
                    fanout_count++;
                }
            }
        }

        // A proper sync chain has exactly 1 fanout (to second stage)
        if (fanout_count > 1) {
            crossing.category = ViolationCategory::Caution;
            crossing.severity = Severity::Medium;
            if (crossing.id.find("CAUTION") == std::string::npos)
                crossing.id = "CAUTION-" + std::to_string(++caution_counter_);
            crossing.rule = "Ac_cdc05";
            crossing.recommendation = "[Ac_cdc05] Data used before completing sync chain. "
                "First sync FF has multiple fanouts.";
        }
    }
}

void SyncVerifier::detectNonPow2FIFO() {
    // For each crossing classified as AsyncFIFO or GrayCode, check if
    // a non-power-of-2 depth can be inferred. Two approaches:
    //   1. Count how many crossings share the same prefix (= bit width of pointer)
    //      and check if 2^width matches a natural overflow (power-of-2 depth).
    //   2. Heuristic: if the source signal name contains a comparison-based
    //      wrap pattern (ptr == CONST → ptr <= 0), flag non-pow2.
    //
    // Limitation: This does not inspect RTL parameters from parent modules.
    // It relies on the pointer bit width and crossing count.

    // Group AsyncFIFO/GrayCode crossings by source prefix
    std::unordered_map<std::string, std::vector<size_t>> prefix_groups;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (c.sync_type != SyncType::AsyncFIFO &&
            c.sync_type != SyncType::GrayCode)
            continue;

        std::string prefix = extractPrefix(c.source_signal);
        prefix_groups[prefix].push_back(i);
    }

    for (auto& [prefix, indices] : prefix_groups) {
        if (indices.empty()) continue;

        // bit_width = number of signals sharing this prefix
        uint64_t bit_width = indices.size();

        // Check if the source FF has fanin suggesting a wrap-around comparison
        // (i.e., non-natural overflow → non-power-of-2 depth).
        // Heuristic: look for any source FF whose fanin contains a constant
        // or a signal matching "depth", "size", "entries" patterns.
        bool has_wrap_comparison = false;
        for (auto idx : indices) {
            auto ff_it = ff_by_path_.find(crossings_[idx].source_signal);
            if (ff_it == ff_by_path_.end()) continue;
            const FFNode* src_ff = ff_it->second;
            for (auto& fanin : src_ff->fanin_signals) {
                std::string lower_fanin = fanin;
                std::transform(lower_fanin.begin(), lower_fanin.end(),
                               lower_fanin.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lower_fanin.find("depth") != std::string::npos ||
                    lower_fanin.find("size") != std::string::npos ||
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
    // Johnson counter heuristic:
    // A Johnson counter with N states uses 2*N bits. The register shifts with
    // feedback: {~q[MSB], q[MSB:1]}. Only 1 bit changes per clock cycle.
    //
    // Detection approach:
    // 1. For multi-bit crossings (AsyncFIFO/GrayCode), check if bit_width
    //    is unusually large (>= 2x expected for the depth).
    // 2. Check if the source FF's fanin includes its own shifted version
    //    (suggesting a shift register with feedback).
    //
    // Limitation: fanin-based detection is heuristic and may produce
    // false positives on other shift-register patterns.

    // Group AsyncFIFO/GrayCode crossings by source prefix
    std::unordered_map<std::string, std::vector<size_t>> prefix_groups;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (c.sync_type != SyncType::AsyncFIFO &&
            c.sync_type != SyncType::GrayCode &&
            c.sync_type != SyncType::TwoFF &&
            c.sync_type != SyncType::ThreeFF)
            continue;

        std::string prefix = extractPrefix(c.source_signal);
        prefix_groups[prefix].push_back(i);
    }

    for (auto& [prefix, indices] : prefix_groups) {
        uint64_t bit_width = indices.size();
        if (bit_width < 4) continue;  // Johnson counter needs at least 4 bits (2 states)

        // Check if source FFs show shift-register-with-negated-feedback pattern.
        // In a Johnson counter, each FF's fanin includes the previous FF in the
        // chain, and the first FF's fanin includes a negated version of the last.
        bool has_shift_pattern = false;
        for (auto idx : indices) {
            auto ff_it = ff_by_path_.find(crossings_[idx].source_signal);
            if (ff_it == ff_by_path_.end()) continue;
            const FFNode* src_ff = ff_it->second;

            // Check if fanin contains another signal from the same prefix group
            // (shift register characteristic)
            for (auto& fanin : src_ff->fanin_signals) {
                std::string fanin_prefix = extractPrefix(fanin);
                // Check if fanin is from the same register group (leaf name match)
                std::string leaf_prefix = prefix;
                auto last_dot = leaf_prefix.rfind('.');
                if (last_dot != std::string::npos)
                    leaf_prefix = leaf_prefix.substr(last_dot + 1);

                std::string fanin_leaf = fanin;
                auto fanin_dot = fanin_leaf.rfind('.');
                if (fanin_dot != std::string::npos)
                    fanin_leaf = fanin_leaf.substr(fanin_dot + 1);

                // Strip index from fanin leaf for comparison
                auto fanin_bracket = fanin_leaf.rfind('[');
                if (fanin_bracket != std::string::npos)
                    fanin_leaf = fanin_leaf.substr(0, fanin_bracket);
                // Strip trailing digits
                auto fpos = fanin_leaf.size();
                while (fpos > 0 && std::isdigit(static_cast<unsigned char>(fanin_leaf[fpos - 1])))
                    --fpos;
                if (fpos < fanin_leaf.size() && fpos > 0)
                    fanin_leaf = fanin_leaf.substr(0, fpos);

                if (fanin_leaf == leaf_prefix) {
                    has_shift_pattern = true;
                    break;
                }
            }
            if (has_shift_pattern) break;
        }

        // Johnson counter: bit_width should be even, and if we can determine
        // expected depth, bit_width >= 2 * depth.
        // Without explicit depth parameter, use the even-width + shift pattern heuristic.
        bool is_even = (bit_width % 2 == 0);

        if (has_shift_pattern && is_even && bit_width >= 4) {
            for (auto idx : indices) {
                auto& c = crossings_[idx];
                c.sync_type = SyncType::JohnsonCounter;
                c.category = ViolationCategory::Info;
                c.severity = Severity::Info;
                c.id = "INFO-" + std::to_string(++info_counter_);
                c.recommendation = "Johnson counter synchronizer detected (" +
                    std::to_string(bit_width) + "-bit for " +
                    std::to_string(bit_width / 2) + " states). "
                    "Valid single-bit-change encoding for non-power-of-2 depths.";
            }
        }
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

        for (auto& fanin : ff->fanin_signals) {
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
            if (!clock_net && module_scope.find('.') == std::string::npos) {
                auto it = clock_db_->net_by_path.find(fanin);
                if (it != clock_db_->net_by_path.end())
                    clock_net = it->second;
            }
            // A toggle divider reads its own Q to compute the next Q. Once
            // that Q is promoted to a generated clock, this self-feedback
            // must not masquerade as another FF sampling a clock as data.
            if (clock_net && clock_net->hier_path == ff->hier_path)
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

    const auto predecessors = buildAliasPredecessors(*clock_db_);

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
        if (!c.source_domain) continue;
        source_groups[c.source_signal].push_back(i);
    }

    for (auto& [signal, indices] : source_groups) {
        // Collect unique dest domain names
        std::unordered_set<std::string> dest_domains;
        for (auto idx : indices) {
            if (crossings_[idx].dest_domain)
                dest_domains.insert(crossings_[idx].dest_domain->canonical_name);
        }

        if (dest_domains.size() < 2) continue;

        // Same source crosses to 2+ different dest domains
        for (auto idx : indices) {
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
            if (c.recommendation.empty())
                c.recommendation = "[Ac_cdc11] Signal crosses to multiple clock domains independently";
            else
                c.recommendation += ". [Ac_cdc11] Signal crosses to multiple clock domains independently";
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
            report.sync_type = crossings_[ci].sync_type;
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

std::vector<const FFNode*> SyncVerifier::syncChain(const FFNode* first) const {
    std::vector<const FFNode*> chain;
    for (const FFNode* stage = first; stage && chain.size() < 4; stage = findNextFF(stage)) {
        if (std::find(chain.begin(), chain.end(), stage) != chain.end())
            break;
        chain.push_back(stage);
    }
    return chain;
}

namespace {

bool isSynchronizedType(SyncType type) {
    return type != SyncType::None;
}

std::string leafOf(const std::string& path) {
    auto dot = path.rfind('.');
    return dot == std::string::npos ? path : path.substr(dot + 1);
}

bool isCaptureReset(const FFNode& dest, const std::string& name) {
    const std::string leaf = leafOf(name);
    return (dest.reset && leaf == leafOf(dest.reset->hier_path)) || ClockTreeAnalyzer::isResetName(leaf);
}

// What a capture-condition leaf is, seen from one crossing's destination.
enum class GuardLeaf {
    Synced,  // stage >= 2 of an eligible synchronizer
    Local,   // destination-domain flop that receives no crossing, or its reset
    Unknown, // anything else: another crossing, another domain, an input port
};

// Decides whether a capture condition is a synchronized qualifier: every
// leaf is known, and the condition can only take the value that loads the
// flop while a synchronized stage enables it.
struct GuardJudge {
    struct Resolved {
        GuardLeaf leaf;
        const FFNode* ff;
        const GuardExpr* logic; // a computed net's driver logic
    };
    const FFNode& dest;
    const std::unordered_map<std::string, const FFNode*>& ff_by_path;
    const std::unordered_set<std::string>& ambiguous_ff_paths;
    std::function<GuardLeaf(const FFNode*)> classify;
    bool ignore_reset_names = false;

    Resolved leaf(const GuardExpr& e) const {
        if (ignore_reset_names && isCaptureReset(dest, e.name))
            return {GuardLeaf::Local, nullptr, nullptr};
        if (e.ff)
            return {classify(e.ff), e.ff, nullptr};
        const auto& name = e.name;
        if (e.hierarchical) {
            const auto ff = ff_by_path.find(name);
            if (ff != ff_by_path.end() && !ambiguous_ff_paths.contains(name))
                return {classify(ff->second), ff->second, nullptr};
            return {GuardLeaf::Unknown, nullptr, nullptr};
        }
        if (dest.reset && name == leafOf(dest.reset->hier_path))
            return {GuardLeaf::Local, nullptr, nullptr};
        // Resolve the name within the FF's own module scope.
        for (std::string scope = dest.hier_path.substr(0, dest.hier_path.rfind('.')); !scope.empty();) {
            if (auto ff = ff_by_path.find(scope + "." + name); ff != ff_by_path.end())
                return {classify(ff->second), ff->second, nullptr};
            if (scope == dest.module_path)
                break;
            auto dot = scope.rfind('.');
            if (dot == std::string::npos)
                break;
            scope.resize(dot);
        }
        if (auto logic = dest.capture_condition_sources.find(name); logic != dest.capture_condition_sources.end())
            return {GuardLeaf::Unknown, nullptr, &logic->second};
        return {GuardLeaf::Unknown, nullptr, nullptr};
    }

    template <typename Pred> static bool all(const std::vector<GuardExpr>& v, Pred pred) {
        return std::all_of(v.begin(), v.end(), pred);
    }

    // An external mask may restrict an enable. It cannot select the
    // expected phase of a synchronizer or participate in a pulse expression.
    bool known(const GuardExpr& e, bool allowMask = true) const {
        using Op = GuardExpr::Op;
        switch (e.op) {
        case Op::Signal: {
            const auto r = leaf(e);
            return r.logic ? known(*r.logic, allowMask) : r.leaf != GuardLeaf::Unknown;
        }
        case Op::Zero:
        case Op::One:
            return true;
        case Op::Opaque:
            return false;
        default: {
            if (e.op == Op::InputMask && !allowMask)
                return false;
            const bool allowOperandMask = allowMask && e.op != Op::Mix;
            return all(e.args, [&](const GuardExpr& a) { return known(a, allowOperandMask); }) &&
                   all(e.controls, [&](const GuardExpr& a) { return known(a, false); });
        }
        }
    }

    // Every value-carrying leaf is a synchronized stage or a constant, so
    // the expression only changes when synchronized stages do (`q2 ^ q3`).
    bool synced(const GuardExpr& e) const {
        using Op = GuardExpr::Op;
        switch (e.op) {
        case Op::Signal: {
            const auto r = leaf(e);
            return r.logic ? synced(*r.logic) : r.leaf == GuardLeaf::Synced;
        }
        case Op::Zero:
        case Op::One:
            return true;
        case Op::InputMask:
        case Op::Opaque:
            return false;
        default:
            return !e.args.empty() && all(e.args, [this](const GuardExpr& a) { return synced(a); });
        }
    }

    // Whether `e == value` can only hold while a synchronized stage enables
    // it, and which synchronized stage values it then implies.
    struct Enable {
        bool ok = false;
        bool vacuous = false; // `e` never takes `value`
        // (stage, level) pairs that hold whenever `e == value`. Empty for an
        // ok result that is an event of synchronized stages (`q2 ^ q3`).
        std::vector<std::pair<const FFNode*, bool>> implied;
    };

    Enable enables(const GuardExpr& e, bool value) const {
        using Op = GuardExpr::Op;
        switch (e.op) {
        case Op::Signal: {
            const auto r = leaf(e);
            if (r.logic)
                return enables(*r.logic, value);
            if (r.leaf != GuardLeaf::Synced)
                return {};
            return {true, false, {{r.ff, value}}};
        }
        case Op::Zero:
        case Op::One: {
            Enable out;
            out.vacuous = (e.op == Op::One) != value;
            out.ok = out.vacuous;
            return out;
        }
        case Op::InputMask:
            return value && e.args.size() == 1 ? enables(e.args.front(), true) : Enable{};
        case Op::Not:
            return e.args.size() == 1 ? enables(e.args.front(), !value) : Enable{};
        case Op::And:
        case Op::Or:
            // AND is true only when every operand is (one synchronized
            // conjunct gates it); it is false when any operand is, and then
            // every operand must be gated, as for a true OR.
            if ((e.op == Op::And) == value)
                return conjunction(e.args, value);
            return disjunction(e.args, value, false);
        case Op::Mix:
            if (synced(e) && hasSignal(e))
                return {true, false, {}};
            return {};
        case Op::Select:
            // Each selected value is gated on its own; a selector may pick
            // the expected phase of a synchronized acknowledge.
            return disjunction(e.args, value, true);
        case Op::Opaque:
            return {};
        }
        return {};
    }

    Enable conjunction(const std::vector<GuardExpr>& args, bool value) const {
        Enable out;
        for (const auto& arg : args) {
            auto part = enables(arg, value);
            if (part.vacuous)
                return part;
            if (!part.ok)
                continue;
            out.ok = true;
            for (const auto& lit : part.implied)
                if (std::find(out.implied.begin(), out.implied.end(), lit) == out.implied.end())
                    out.implied.push_back(lit);
        }
        return out;
    }

    // Every operand must be gated. Unless the operands are alternatives
    // picked by a selector, gating one operand on a stage being high and
    // another on it being low leaves the stage out of the result
    // (`v2 | !v2 & lq` loads whenever `lq` does).
    Enable disjunction(const std::vector<GuardExpr>& args, bool value, bool selected) const {
        std::vector<Enable> parts;
        for (const auto& arg : args) {
            auto part = enables(arg, value);
            if (!part.ok)
                return {};
            if (!part.vacuous)
                parts.push_back(std::move(part));
        }
        if (parts.empty()) {
            Enable out;
            out.ok = out.vacuous = !args.empty();
            return out;
        }
        if (!selected)
            for (const auto& x : parts)
                for (const auto& [ff, level] : x.implied)
                    for (const auto& y : parts)
                        if (std::find(y.implied.begin(), y.implied.end(), std::make_pair(ff, !level)) !=
                            y.implied.end())
                            return {};
        Enable out = parts.front();
        for (size_t i = 1; i < parts.size(); ++i)
            std::erase_if(out.implied, [&](const auto& lit) {
                return std::find(parts[i].implied.begin(), parts[i].implied.end(), lit) == parts[i].implied.end();
            });
        return out;
    }

    bool hasSignal(const GuardExpr& e) const {
        return e.op == GuardExpr::Op::Signal ||
               std::any_of(e.args.begin(), e.args.end(), [this](const GuardExpr& a) { return hasSignal(a); });
    }

    // Synchronized stages the condition reads, each with the computed net
    // it was reached through (empty when named directly).
    void syncedLeaves(const GuardExpr& e, std::vector<std::pair<const FFNode*, std::string>>& out,
                      const std::string& via = {}) const {
        if (e.op == GuardExpr::Op::Signal) {
            const auto r = leaf(e);
            if (r.logic)
                syncedLeaves(*r.logic, out, via.empty() ? e.name : via);
            else if (r.leaf == GuardLeaf::Synced &&
                     std::none_of(out.begin(), out.end(), [&](const auto& seen) { return seen.first == r.ff; }))
                out.emplace_back(r.ff, via);
            return;
        }
        for (const auto& a : e.args)
            syncedLeaves(a, out, via);
        for (const auto& a : e.controls)
            syncedLeaves(a, out, via);
    }
};

} // namespace

void SyncVerifier::detectQualifiedCrossings() {
    // Stage >= 2 of each synchronizer chain, by source domain. The first
    // stage may be metastable and never qualifies a capture.
    struct SyncedEnable {
        const ClockDomain* source_domain;
        size_t crossing;
    };
    std::unordered_map<const FFNode*, SyncedEnable> synced_enable_domain;
    for (size_t ci = 0; ci < crossings_.size(); ++ci) {
        const auto& c = crossings_[ci];
        if (!isSynchronizedType(c.sync_type) || !c.source_domain)
            continue;
        auto it = ff_by_path_.find(c.dest_signal);
        if (it == ff_by_path_.end())
            continue;
        const auto chain = syncChain(it->second);
        for (size_t i = 1; i < chain.size(); ++i)
            synced_enable_domain.emplace(chain[i], SyncedEnable{c.source_domain, ci});
    }
    std::unordered_set<size_t> qualified;
    // Flops that capture another domain's data directly (first synchronizer
    // stages included); a qualifier reading one is not synchronized.
    std::unordered_set<const FFNode*> crossing_dests;
    for (const auto& c : crossings_)
        if (auto it = ff_by_path_.find(c.dest_signal); it != ff_by_path_.end())
            crossing_dests.insert(it->second);
    std::unordered_set<size_t> used_enables;
    if (synced_enable_domain.empty())
        return;

    for (auto& c : crossings_) {
        if (c.sync_type != SyncType::None || !c.source_domain || !c.dest_domain)
            continue;
        if (c.category != ViolationCategory::Violation && c.category != ViolationCategory::Caution)
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01")
            continue;
        auto dest_it = ff_by_path_.find(c.dest_signal);
        if (dest_it == ff_by_path_.end())
            continue;
        const FFNode* dest = dest_it->second;
        // A synchronizer stage >= 2 from the capture's source domain, clocked
        // with the destination.
        auto syncedEnable = [&](const FFNode* ff) -> const SyncedEnable* {
            auto enable = synced_enable_domain.find(ff);
            if (enable == synced_enable_domain.end() || !enable->second.source_domain->isSameDomain(*c.source_domain) ||
                ff->domain != dest->domain)
                return nullptr;
            return &enable->second;
        };
        const auto classify = [&](const FFNode* ff) {
            if (syncedEnable(ff))
                return GuardLeaf::Synced;
            return ff->domain == dest->domain && !crossing_dests.contains(ff) ? GuardLeaf::Local : GuardLeaf::Unknown;
        };
        const GuardJudge judge{*dest, ff_by_path_, ambiguous_ff_paths_, classify};
        // The flop loads when any of its load paths is taken; that condition
        // must only hold while a synchronized stage enables it: `v2 & lq`
        // qualifies, `v2 | lq` does not.
        GuardExpr load;
        load.op = GuardExpr::Op::Or;
        load.args = dest->load_guards;
        if (load.args.empty() || !judge.known(load))
            continue;
        const auto verdict = judge.enables(load, true);
        if (!verdict.ok || verdict.vacuous)
            continue;
        std::vector<std::pair<const FFNode*, std::string>> stages;
        judge.syncedLeaves(load, stages);
        if (stages.empty())
            continue;
        const auto& [qualifier, via] = stages.front();
        const std::string qualifier_name =
            via.empty() ? qualifier->hier_path : via + " (from " + qualifier->hier_path + ")";
        for (const auto& stage : stages)
            if (const auto* enable = syncedEnable(stage.first))
                used_enables.insert(enable->crossing);
        c.sync_type = SyncType::MuxSync;
        c.category = ViolationCategory::Info;
        c.severity = Severity::Info;
        c.id = "INFO-" + std::to_string(++info_counter_);
        c.recommendation = "[Ac_cdc01] Bundled-data transfer: capture is qualified by synchronized enable " +
                           qualifier_name + ". Keep the data stable while the enable is asserted.";
        c.rationale = "The destination FF only loads while a multi-flop synchronized enable from the same "
                      "source domain is asserted (MCP / enable synchronizer).";
        const auto source = ff_by_path_.find(c.source_signal);
        if (c.relationship == "asynchronous" && dest->direct_data_load && source != ff_by_path_.end() &&
            source->second->free_running_update && source->second->width == dest->width &&
            source->second->module_path == dest->module_path &&
            dest->fanin_signals.front() == leafOf(c.source_signal)) {
            c.category = ViolationCategory::Caution;
            c.severity = Severity::Medium;
            c.id = "CAUTION-" + std::to_string(++caution_counter_);
            c.rule = "Ac_datahold01a";
            c.recommendation = "[Ac_datahold01a] The synchronized enable controls when the destination captures, "
                               "but the source register changes on every non-reset source edge. Hold the payload "
                               "until the destination captures it, or use a handshaked transfer.";
        }
        qualified.insert(static_cast<size_t>(&c - crossings_.data()));
    }

    // The enable and the data it qualifies form one bundle, not independent
    // reconverging bits. Drop an Ac_cdc03 that only that bundle caused.
    for (size_t ei : used_enables) {
        auto& enable = crossings_[ei];
        if (enable.rule != "Ac_cdc03" || !enable.source_domain || !enable.dest_domain)
            continue;
        bool other = false;
        for (size_t i = 0; i < crossings_.size() && !other; ++i) {
            const auto& c = crossings_[i];
            other = i != ei && !qualified.contains(i) && isSynchronizedType(c.sync_type) && c.source_domain &&
                    c.dest_domain && c.source_domain->isSameDomain(*enable.source_domain) &&
                    c.dest_domain->isSameDomain(*enable.dest_domain);
        }
        if (other)
            continue;
        enable.category = ViolationCategory::Info;
        enable.severity = Severity::Info;
        enable.id = "INFO-" + std::to_string(++info_counter_);
        enable.rule = "Ac_cdc01";
        enable.recommendation = "Synchronized enable of a bundled-data transfer.";
    }
}

void SyncVerifier::detectFastToSlowPulse() {
    for (auto& c : crossings_) {
        if (c.category != ViolationCategory::Info || !isSynchronizedType(c.sync_type))
            continue;
        if (c.sync_type != SyncType::TwoFF && c.sync_type != SyncType::ThreeFF)
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01")
            continue;
        if (c.relationship != "asynchronous" || !c.source_domain || !c.dest_domain || !c.source_domain->source ||
            !c.dest_domain->source)
            continue;
        const auto& src_period = c.source_domain->source->period_ns;
        const auto& dst_period = c.dest_domain->source->period_ns;
        // At least a 2x period ratio: a one-cycle source pulse then covers
        // under half a destination cycle. Near-equal clocks are left alone
        // because a level and a pulse look the same structurally.
        if (!src_period || !dst_period || !(*src_period > 0) || *dst_period < 2.0 * *src_period)
            continue;
        auto src_it = ff_by_path_.find(c.source_signal);
        if (src_it == ff_by_path_.end())
            continue;
        const FFNode* src = src_it->second;
        if (src->width != 1 || !src->fanin_populated)
            continue;
        // An active-low pulse can load only constants, with its trigger in a guard.
        const bool active_low_pulse = src->active_low_self_clearing && !ambiguous_ff_paths_.contains(c.source_signal);
        if (src->fanin_signals.empty() && !active_low_pulse)
            continue;
        // Feedback can hold a level or encode a toggle. A proven self-clear
        // still produces a one-cycle pulse.
        const std::string leaf = leafOf(src->hier_path);
        const bool feedback = src->self_feedback || std::find(src->fanin_signals.begin(), src->fanin_signals.end(),
                                                              leaf) != src->fanin_signals.end();
        // A reset (async, or a reset-named sync clear) only forces a
        // constant; it does not hold the level.
        const std::string reset_leaf = src->reset ? leafOf(src->reset->hier_path) : std::string{};
        const bool gated =
            std::any_of(src->capture_conditions.begin(), src->capture_conditions.end(), [&](const std::string& cond) {
                return cond != reset_leaf && !ClockTreeAnalyzer::isResetName(cond);
            });
        if ((feedback || gated) && !src->self_clearing && !active_low_pulse)
            continue;
        c.category = ViolationCategory::Caution;
        c.severity = Severity::Medium;
        c.id = "CAUTION-" + std::to_string(++caution_counter_);
        c.rule = "Ac_cdc01a";
        c.recommendation = "[Ac_cdc01a] Source register can pulse for one " + c.source_domain->canonical_name +
                           " cycle, shorter than a " + c.dest_domain->canonical_name +
                           " cycle; the synchronizer may miss it. Use a toggle (pulse) synchronizer or a "
                           "req/ack handshake, or stretch the pulse.";
        c.rationale = "SDC periods make the source clock at least twice as fast as the destination clock, and ";
        if (active_low_pulse)
            c.rationale += "the source FF returns high on the next source edge after going low.";
        else
            c.rationale += src->self_clearing ? "the source FF clears on the next source edge after going high."
                                              : "the source FF is updated every cycle with no hold condition.";
    }
}

void SyncVerifier::detectSyncConvergence() {
    struct Arrival {
        size_t crossing;
        const ClockDomain* source_domain;
    };
    const auto asynchronous = [&](const ClockDomain* a, const ClockDomain* b) {
        return a->source && b->source && (clock_db_ ? clock_db_->isAsynchronous(a, b) : a->source != b->source);
    };
    std::unordered_map<const FFNode*, std::vector<Arrival>> arrivals;
    std::unordered_map<const FFNode*, std::vector<Arrival>> synced_stages;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        const auto& c = crossings_[i];
        if (!isSynchronizedType(c.sync_type) || !c.source_domain || !c.dest_domain)
            continue;
        if (c.category == ViolationCategory::Waived)
            continue;
        auto it = ff_by_path_.find(c.dest_signal);
        if (it == ff_by_path_.end())
            continue;
        const auto chain = syncChain(it->second);
        if (chain.size() < 2)
            continue;
        if (asynchronous(c.source_domain, c.dest_domain)) {
            for (size_t stage = 1; stage < chain.size(); ++stage) {
                const auto* ff = chain[stage];
                // A single-data-input load with an enable may look like the
                // next sync stage to the chain walker. Its input is the arrival.
                if (std::any_of(ff->capture_conditions.begin(), ff->capture_conditions.end(),
                                [&](const auto& name) { return !isCaptureReset(*ff, name); }))
                    break;
                synced_stages[ff].push_back({i, c.source_domain});
            }
        }
        auto out = edges_from_.find(chain.back());
        if (out == edges_from_.end())
            continue;
        std::unordered_set<const FFNode*> seen;
        for (const auto* edge : out->second) {
            if (!edge->dest || edge->dest->domain != chain.back()->domain)
                continue;
            // Storing synchronized bits side by side (`st <= {xb, yb}`) or
            // renaming them combines nothing; only gates or muxes converge.
            if (!edge->has_logic && !edge->rhs_logic)
                continue;
            if (std::find(chain.begin(), chain.end(), edge->dest) != chain.end())
                continue;
            if (seen.insert(edge->dest).second)
                arrivals[edge->dest].push_back({i, c.source_domain});
        }
    }
    const auto report = [&](const FFNode& consumer, size_t crossing) {
        auto& c = crossings_[crossing];
        if (!c.rule.empty() && c.rule != "Ac_cdc01" && c.rule != "Ac_cdc03")
            return;
        if (c.category == ViolationCategory::Info) {
            c.category = ViolationCategory::Caution;
            c.severity = Severity::Medium;
            c.id = "CAUTION-" + std::to_string(++caution_counter_);
        }
        c.rule = "Ac_conv03";
        c.recommendation = "[Ac_conv03] Synchronized signals from different source domains converge in " +
                           consumer.hier_path +
                           "; their relative timing is undefined. Synchronize them as one group in a "
                           "common domain, or verify the logic tolerates any arrival order.";
    };
    for (const auto& [consumer, list] : arrivals) {
        std::unordered_set<const ClockSource*> sources;
        for (const auto& a : list)
            sources.insert(a.source_domain->source);
        if (sources.size() < 2)
            continue;
        for (const auto& a : list)
            report(*consumer, a.crossing);
    }
    if (synced_stages.empty())
        return;

    // The FF edges describe data reads. With one non-constant load, any
    // incoming data edge belongs to the same assignment as its load guard.
    std::unordered_map<const FFNode*, std::vector<Arrival>> guarded_loads;
    for (const auto& edge : edges_) {
        if (!edge.source || !edge.dest || edge.source->domain != edge.dest->domain ||
            edge.dest->load_guards.size() != 1 || edge.dest->load_guards.front().args.empty())
            continue;
        if (auto stage = synced_stages.find(edge.source); stage != synced_stages.end()) {
            auto& data = guarded_loads[edge.dest];
            data.insert(data.end(), stage->second.begin(), stage->second.end());
        }
    }
    for (const auto& consumer : ff_nodes_) {
        const auto data = guarded_loads.find(consumer.get());
        if (data == guarded_loads.end())
            continue;
        const auto classify = [&](const FFNode* ff) {
            if (ff->domain != consumer->domain)
                return GuardLeaf::Unknown;
            if (ff != consumer.get() && !isCaptureReset(*consumer, ff->hier_path) && synced_stages.contains(ff))
                return GuardLeaf::Synced;
            return GuardLeaf::Local;
        };
        const GuardJudge judge{*consumer, ff_by_path_, ambiguous_ff_paths_, classify, true};
        const auto& load = consumer->load_guards.front();
        if (!judge.known(load))
            continue;
        const auto verdict = judge.enables(load, true);
        if (!verdict.ok || verdict.vacuous)
            continue;
        std::vector<std::pair<const FFNode*, std::string>> guard_stages;
        judge.syncedLeaves(load, guard_stages);
        for (const auto& [stage, via] : guard_stages) {
            for (const auto& guard : synced_stages.at(stage)) {
                for (const auto& arrival : data->second) {
                    if (!asynchronous(arrival.source_domain, guard.source_domain))
                        continue;
                    if (crossings_[arrival.crossing].rule != "Ac_conv03")
                        report(*consumer, arrival.crossing);
                    if (crossings_[guard.crossing].rule != "Ac_conv03")
                        report(*consumer, guard.crossing);
                }
            }
        }
    }
}

void SyncVerifier::detectClockSetupIssues() {
    int floating_clock_count = 0;
    for (const auto& ff : ff_nodes_) {
        if (ff->floating_clock_source.empty())
            continue;
        CrossingReport report;
        report.id = "VIOLATION-OPEN-CLOCK-" + std::to_string(++floating_clock_count);
        report.category = ViolationCategory::Violation;
        report.severity = Severity::High;
        report.source_signal = ff->floating_clock_source;
        report.dest_signal = ff->hier_path;
        report.dest_domain = ff->domain;
        report.rule = "Clock_info03b";
        report.rationale = "The flop clock traces to an unconnected child input with no default or driver.";
        report.recommendation = "Connect the child clock input to the intended clock source.";
        crossings_.push_back(std::move(report));
    }
    if (!clock_db_)
        return;
    auto firstSink = [&](const ClockSource* source) -> const FFNode* {
        for (const auto& ff : ff_nodes_)
            if (ff->domain && ff->domain->source == source)
                return ff.get();
        return nullptr;
    };
    for (const auto& clock : clock_db_->sources) {
        std::string rule;
        std::string recommendation;
        if (clock->inferred_divider) {
            // Ac_cdc10 covers registered data used as an undeclared clock; an
            // inferred toggle divider is the same hazard (Clock_info01).
            rule = "Ac_cdc10";
            recommendation = "[Ac_cdc10, Clock_info01] A flop output (divider) is used as a clock; the derived "
                             "domain is only inferred. Declare it with create_generated_clock, or use a clock "
                             "enable.";
        } else if (clock_db_->sdc_loaded && clock->type == ClockSource::Type::AutoDetected &&
                   !clock->is_unsafe_comb_clock && clock_db_->top_input_ports.contains(clock->origin_signal)) {
            rule = "Clock_info03a";
            recommendation = "[Clock_info03a] Primary input " + clock->origin_signal +
                             " clocks flops but has no create_clock in the SDC.";
        } else {
            continue;
        }
        const FFNode* sink = firstSink(clock.get());
        if (!sink)
            continue;
        CrossingReport report;
        report.id = "CAUTION-" + std::to_string(++caution_counter_);
        report.category = ViolationCategory::Caution;
        report.severity = Severity::Low;
        report.source_signal = clock->origin_signal;
        report.dest_signal = sink->hier_path;
        report.dest_domain = sink->domain;
        report.rule = rule;
        report.recommendation = recommendation;
        crossings_.push_back(std::move(report));
    }
    detectUnconstrainedInputPorts();
}

void SyncVerifier::detectUnconstrainedInputPorts() {
    if (!clock_db_ || !clock_db_->sdc_loaded || clock_db_->top_input_reach.empty())
        return;
    // Clock and reset inputs are covered by create_clock / reset checks.
    std::unordered_set<std::string> excluded;
    auto excludeReach = [&](const std::string& path) {
        if (auto it = clock_db_->top_input_reach.find(path); it != clock_db_->top_input_reach.end())
            excluded.insert(it->second.begin(), it->second.end());
    };
    for (const auto& clock : clock_db_->sources)
        excludeReach(clock->origin_signal);
    for (const auto& net : clock_db_->nets)
        excludeReach(net->hier_path);
    for (const auto& reset : clock_db_->resets)
        excludeReach(reset->declared_path.empty() ? reset->hier_path : reset->declared_path);

    std::unordered_set<std::string> reported;
    for (const auto& ff : ff_nodes_) {
        if (!ff || ff->module_path.empty())
            continue;
        for (const auto& port : ff->setup_input_ports) {
            if (excluded.contains(port) || clock_db_->sdc_input_delay_ports.contains(port) ||
                !reported.insert(port).second)
                continue;
            CrossingReport report;
            report.id = "INFO-" + std::to_string(++info_counter_);
            report.category = ViolationCategory::Info;
            report.severity = Severity::Info;
            report.source_signal = port;
            report.dest_signal = ff->hier_path;
            report.dest_domain = ff->domain;
            report.rule = "Setup_port01";
            report.recommendation = "[Setup_port01] Primary input " + port + " reaches flop " + ff->hier_path +
                                    " but has no set_input_delay in the SDC, so its clock domain is unknown. "
                                    "Add set_input_delay -clock <clk>, or declare it asynchronous and "
                                    "synchronize it.";
            crossings_.push_back(std::move(report));
        }
    }
}

} // namespace sv_cdccheck
