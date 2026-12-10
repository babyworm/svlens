#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/ast_utils.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/types/Type.h"
#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"
#include "slang/ast/ASTVisitor.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <deque>
#include <iostream>
#include <limits>
#include <optional>
#include <unordered_set>
#include <utility>

namespace sv_cdccheck {

ConnectivityBuilder::ConnectivityBuilder(slang::ast::Compilation& compilation,
                                         const std::vector<std::unique_ptr<FFNode>>& ff_nodes)
    : compilation_(compilation), ff_nodes_(ff_nodes) {}

std::unordered_map<std::string, FFNode*> ConnectivityBuilder::buildFFOutputMap() const {
    std::unordered_map<std::string, FFNode*> map;
    for (auto& ff : ff_nodes_) {
        // Primary key: full hierarchical path (unique, no collisions)
        map[ff->hier_path] = ff.get();
    }
    return map;
}

// Extract signal name from a NamedValueExpression. Also unwraps a single
// bit-select / range-select / conversion so a port connection written as
// `.d_src_i(wptr_q[i])` or `.d_src_i(wptr_q[3:0])` still maps the port to
// the underlying register name `wptr_q`.
static std::string extractExprSignalName(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    const slang::ast::Expression* current = &expr;
    while (true) {
        if (current->kind == EK::NamedValue) {
            return std::string(
                current->as<slang::ast::NamedValueExpression>().symbol.name);
        }
        if (current->kind == EK::HierarchicalValue) {
            // For hierarchical port connections like
            // `.d_i(u_a.q)`, return the FULL hierarchical path so
            // findFFByName can resolve the FFNode directly via
            // output_map. Returning just the leaf name "q" would
            // be ambiguous when multiple submodules share the
            // same internal signal name.
            return current->as<slang::ast::ValueExpressionBase>()
                .symbol.getHierarchicalPath();
        }
        if (current->kind == EK::ElementSelect) {
            current = &current->as<slang::ast::ElementSelectExpression>().value();
            continue;
        }
        if (current->kind == EK::RangeSelect) {
            current = &current->as<slang::ast::RangeSelectExpression>().value();
            continue;
        }
        if (current->kind == EK::Conversion) {
            current = &current->as<slang::ast::ConversionExpression>().operand();
            continue;
        }
        return "";
    }
}

// Build port-to-actual-signal map for an instance: port_name -> actual_signal_name
static std::unordered_map<std::string, std::string> buildPortMap(
    const slang::ast::InstanceSymbol& inst)
{
    std::unordered_map<std::string, std::string> port_map;
    for (auto* conn : inst.getPortConnections()) {
        if (!conn) continue;
        auto* expr = conn->getExpression();
        if (!expr) continue;
        std::string actual = extractExprSignalName(*expr);
        if (!actual.empty()) {
            port_map[std::string(conn->port.name)] = actual;
        }
    }
    return port_map;
}

// Extract signal name from an expression, handling Assignment expressions
// (slang models output port connections as assignments: wire = port_internal)
static std::string extractWireNameFromExpr(const slang::ast::Expression& expr) {
    // Simple named value
    if (expr.kind == slang::ast::ExpressionKind::NamedValue) {
        return std::string(expr.as<slang::ast::NamedValueExpression>().symbol.name);
    }
    // Output port: Assignment expression where LHS is the wire
    if (expr.kind == slang::ast::ExpressionKind::Assignment) {
        auto& assign = expr.as<slang::ast::AssignmentExpression>();
        if (assign.left().kind == slang::ast::ExpressionKind::NamedValue) {
            return std::string(
                assign.left().as<slang::ast::NamedValueExpression>().symbol.name);
        }
    }
    return "";
}

// Build a map: wire/signal name -> FFNode* for output ports of child instances
// E.g., if child u_a has output q connected to wire_ab, map wire_ab -> u_a.q FF
static void buildWireToFFMap(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    std::unordered_map<std::string, FFNode*>& wire_map)
{
    for (auto& member : inst.body.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& child = member.as<slang::ast::InstanceSymbol>();
        std::string child_path = inst_path + "." + std::string(child.name);

        for (auto* conn : child.getPortConnections()) {
            if (!conn) continue;
            // Only care about output ports
            if (conn->port.kind != slang::ast::SymbolKind::Port) continue;
            auto& port_sym = conn->port.as<slang::ast::PortSymbol>();
            if (port_sym.direction != slang::ast::ArgumentDirection::Out) continue;
            auto* expr = conn->getExpression();
            if (!expr) continue;
            std::string wire_name = extractWireNameFromExpr(*expr);
            if (wire_name.empty()) continue;

            // Check if the port corresponds to an FF output directly
            std::string ff_path = child_path + "." + std::string(conn->port.name);
            auto it = output_map.find(ff_path);
            if (it != output_map.end()) {
                wire_map[wire_name] = it->second;
                continue;
            }

            // Otherwise, the output port may be driven by a continuous
            // assign inside the child: `assign port_name = local_ff;`.
            // Chase one level of cont-assign indirection so that the
            // wire still resolves back to the underlying FF.
            std::string port_name(conn->port.name);
            for (auto& child_member : child.body.members()) {
                if (child_member.kind != slang::ast::SymbolKind::ContinuousAssign)
                    continue;
                auto& ca = child_member.as<slang::ast::ContinuousAssignSymbol>();
                auto& ca_expr = ca.getAssignment();
                if (ca_expr.kind != slang::ast::ExpressionKind::Assignment) continue;
                auto& assign_expr = ca_expr.as<slang::ast::AssignmentExpression>();
                if (assign_expr.left().kind != slang::ast::ExpressionKind::NamedValue)
                    continue;
                std::string lhs_name(
                    assign_expr.left().as<slang::ast::NamedValueExpression>().symbol.name);
                if (lhs_name != port_name) continue;
                // RHS should be a NamedValue or simple expression naming the source FF
                std::string rhs_name = extractExprSignalName(assign_expr.right());
                if (rhs_name.empty()) continue;
                auto src_it = output_map.find(child_path + "." + rhs_name);
                if (src_it != output_map.end()) {
                    wire_map[wire_name] = src_it->second;
                    break;
                }
            }
        }
    }
}

// A net or variable driven as a whole by continuous assigns, net declaration
// assignments or the writes of combinational always blocks: the signals they
// read and the values they assign. One value reading one signal is an alias
// that the ancestor resolution in findFFByName follows.
struct ContAssign {
    std::vector<std::string> signals;
    std::vector<const slang::ast::Expression*> values;
};
using ContAssigns = std::unordered_map<std::string, ContAssign>;

// Stack of ancestor cont_assigns maps, parallel to parent_port_chain.
// Maintained by processInstanceEdges via push/pop around the recursive
// descent so findFFByName can chase `assign d_o = d_i;` /
// `always_comb d_o = d_i;` renames at any ancestor level. File-scope
// rather than threaded through every function signature because the
// chain is conceptually 1:1 with parent_port_chain and refactoring
// every helper signature would hurt readability for a localized
// detail. Each entry points at the map of an instance whose children are
// being walked, so it outlives its place on the stack.
namespace {
thread_local std::vector<const ContAssigns*> g_parent_cont_chain;
}

// Find an FFNode by signal name within a given instance scope.
// Uses port_map to resolve port names to actual parent signals,
// and wire_map to resolve parent wires to FF outputs.
// `parent_port_chain` is a stack of (port_map, parent_path) for ancestors
// that lets the resolver walk port chains across multiple submodule
// boundaries when a port maps to another port (Finding 2 fix).
static FFNode* findFFByName(
    const std::string& sig_name,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, std::string>& port_map,
    const std::unordered_map<std::string, FFNode*>& wire_map,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain = {})
{
    // Try full scoped path first (same instance)
    std::string full_name = inst_path + "." + sig_name;
    auto it = output_map.find(full_name);
    if (it != output_map.end())
        return it->second;

    // Try just the signal name as a full path
    it = output_map.find(sig_name);
    if (it != output_map.end())
        return it->second;

    // Try normalized forms for generate-array hier-refs:
    // slang's `getHierarchicalPath()` uses `gen_blk[1]` syntax, but
    // ff_classifier's `getExternalName()` flattens labeled genvar
    // entries to `genblk1` (drop label-internal underscores AND
    // brackets). Without this normalization, hierarchical reads
    // into labeled generate-array entries fall through to the slow
    // suffix scan or are lost entirely.
    if (sig_name.find('[') != std::string::npos) {
        // Variant A: drop brackets only -> "gen_blk1"
        std::string no_brackets;
        no_brackets.reserve(sig_name.size());
        for (char c : sig_name) {
            if (c != '[' && c != ']')
                no_brackets.push_back(c);
        }
        // Variant B: ALSO drop underscores inside any alphanumeric
        // segment that ends in digits -> "gen_blk1" -> "genblk1".
        // We process per-segment (split by '.') so module-level
        // underscores like "gar_top" or "u_sub" are preserved.
        std::string flattened;
        flattened.reserve(no_brackets.size());
        size_t seg_start = 0;
        for (size_t i = 0; i <= no_brackets.size(); ++i) {
            if (i == no_brackets.size() || no_brackets[i] == '.') {
                std::string seg = no_brackets.substr(seg_start, i - seg_start);
                bool ends_in_digit = !seg.empty() &&
                    std::isdigit(static_cast<unsigned char>(seg.back()));
                if (ends_in_digit) {
                    // Strip underscores between letters in this segment
                    std::string compact;
                    compact.reserve(seg.size());
                    for (size_t j = 0; j < seg.size(); ++j) {
                        char c = seg[j];
                        if (c == '_' && j > 0 && j + 1 < seg.size() &&
                            std::isalpha(static_cast<unsigned char>(seg[j - 1])) &&
                            std::isalpha(static_cast<unsigned char>(seg[j + 1]))) {
                            continue;
                        }
                        compact.push_back(c);
                    }
                    flattened += compact;
                } else {
                    flattened += seg;
                }
                if (i < no_brackets.size()) flattened.push_back('.');
                seg_start = i + 1;
            }
        }
        it = output_map.find(no_brackets);
        if (it != output_map.end()) return it->second;
        it = output_map.find(flattened);
        if (it != output_map.end()) return it->second;

        // Last resort: parent-prefix + index-N + leaf suffix scan.
        // Slang's `getExternalName()` may reuse `genblk<N>` even when
        // the source label is `: gen_2stage` (digit-medial label
        // names trigger this fallback). Walk output_map for entries
        // whose path = `<parent>.<anything><N>.<leaf>`.
        size_t bracket_open = sig_name.find('[');
        size_t bracket_close = sig_name.find(']', bracket_open);
        if (bracket_open != std::string::npos &&
            bracket_close != std::string::npos &&
            bracket_close > bracket_open + 1) {
            // Parent prefix: everything up to the dot before the
            // generate label that owns the index.
            size_t label_dot = sig_name.rfind('.', bracket_open);
            if (label_dot != std::string::npos) {
                std::string parent_prefix = sig_name.substr(0, label_dot + 1);
                std::string idx = sig_name.substr(
                    bracket_open + 1, bracket_close - bracket_open - 1);
                std::string suffix = sig_name.substr(bracket_close + 1);
                // Pattern: starts with parent_prefix, ends with
                // `<idx>` + suffix (e.g., "1.q_inner"), with any
                // alphanumeric label in between.
                std::string idx_suffix = idx + suffix;
                // Round 31 US-31A: collect all matching paths and
                // return the lexicographically-smallest one. The
                // prior `return ff` inside the loop returned the
                // first hit in unordered_map iteration order, which
                // is implementation-defined when two sibling labels
                // (e.g. "top.a1.x" and "top.b1.x") share the same
                // parent_prefix + idx_suffix. Lexicographic tie-
                // break gives a deterministic, debuggable result.
                std::vector<std::pair<const std::string*, FFNode*>> matches;
                matches.reserve(4);
                for (auto& [path, ff] : output_map) {
                    if (!path.starts_with(parent_prefix)) continue;
                    if (!path.ends_with(idx_suffix)) continue;
                    // Architect Round 11 hardening: ensure the
                    // matched path has exactly ONE label segment
                    // between parent_prefix and idx_suffix. Without
                    // this guard, a nested generate at a deeper
                    // scope could collide via the same suffix
                    // pattern.
                    size_t middle_start = parent_prefix.size();
                    size_t middle_end = path.size() - idx_suffix.size();
                    if (middle_end <= middle_start) continue;
                    auto middle = std::string_view(path).substr(
                        middle_start, middle_end - middle_start);
                    if (middle.find('.') != std::string_view::npos) continue;
                    matches.emplace_back(&path, ff);
                }
                if (!matches.empty()) {
                    auto best = std::min_element(
                        matches.begin(), matches.end(),
                        [](const auto& a, const auto& b) {
                            return *a.first < *b.first;
                        });
                    return best->second;
                }
            }
        }
    }

    // Resolve through port connection: sig_name is a port, trace to actual signal.
    // Walk up the parent_port_chain so that a port wired to another port at
    // the next level is also resolved (multi-level submodule traversal).
    std::string current = sig_name;
    auto pit = port_map.find(current);
    if (pit == port_map.end()) {
        // Only a non-port signal may use a local/ancestor wire map by its
        // unqualified name. An input port with the same spelling can be
        // connected to a different parent net.
        auto wit = wire_map.find(sig_name);
        if (wit != wire_map.end())
            return wit->second;
    }
    if (pit != port_map.end()) {
        current = pit->second;
        // If port_map produced a fully hierarchical path (e.g., a
        // hierarchical port connection like `.d_i(u_a.q)` whose
        // extractExprSignalName resolved to `top.u_a.q`), try a
        // direct output_map lookup before any further qualification.
        if (current.find('.') != std::string::npos) {
            it = output_map.find(current);
            if (it != output_map.end())
                return it->second;
        }
        // Try wire_map / output_map at each ancestor level.
        auto wit_local = wire_map.find(current);
        if (wit_local != wire_map.end())
            return wit_local->second;

        std::string parent_path;
        auto last_dot = inst_path.rfind('.');
        if (last_dot != std::string::npos) {
            parent_path = inst_path.substr(0, last_dot);
            std::string parent_full = parent_path + "." + current;
            it = output_map.find(parent_full);
            if (it != output_map.end())
                return it->second;
        }

        // Walk up through the ancestor port_maps -- each iteration takes
        // the current resolved name and tries to translate it through the
        // next parent's port_map. Bounded by chain length so this is O(D).
        // Before attempting port_map at each level, try the ancestor's
        // cont_assigns (continuous assigns and `always_comb wire = signal`
        // collected at that level) to chase internal-wire renames such
        // as the OpenTitan prim_flop_2sync `always_comb d_o = d_i;`
        // pattern.
        // Invariant guard: g_parent_cont_chain and parent_port_chain
        // are two parallel stacks pushed/popped at separate call
        // sites in processInstanceEdges and processScopeForEdges.
        // The cidx walk below assumes one entry of cont-assigns per
        // entry of port-chain. If the parallel push/pop ever
        // diverges, the index arithmetic silently reads a wrong
        // ancestor's cont-assigns. Assert the invariant here so any
        // future refactor that breaks it surfaces in tests instead
        // of producing silent misclassification. The "or empty"
        // branch lets the no-ancestor case (root-level call) pass.
        // (Code-reviewer Round 12 #4.)
        assert((g_parent_cont_chain.size() == parent_port_chain.size()) ||
               g_parent_cont_chain.empty());
        size_t cidx = g_parent_cont_chain.size();
        for (auto rit = parent_port_chain.rbegin();
             rit != parent_port_chain.rend(); ++rit) {
            const auto& [ancestor_port_map, ancestor_path] = *rit;
            // Try ancestor's cont_assigns first: if `current` is the LHS
            // of an `assign x = y;` style binding, follow to the RHS and
            // continue the resolution from there. Each alias target may
            // itself be a sibling instance's output net (wire_map) or an
            // FF in the ancestor scope, so check both before requiring a
            // port mapping; otherwise `assign w2 = w1;` between two child
            // instances hides the crossing.
            if (cidx > 0) {
                --cidx;
                const auto& ancestor_cont = *g_parent_cont_chain[cidx];
                constexpr int kMaxAliasHops = 8;
                for (int hop = 0; hop < kMaxAliasHops; ++hop) {
                    auto cit = ancestor_cont.find(current);
                    if (cit == ancestor_cont.end() || cit->second.signals.size() != 1 ||
                        cit->second.values.size() != 1)
                        break;
                    current = cit->second.signals.front();
                    auto wit_alias = wire_map.find(current);
                    if (wit_alias != wire_map.end())
                        return wit_alias->second;
                    it = output_map.find(ancestor_path + "." + current);
                    if (it != output_map.end())
                        return it->second;
                }
            }
            auto ait = ancestor_port_map.find(current);
            if (ait == ancestor_port_map.end()) break;
            current = ait->second;
            auto wit_anc = wire_map.find(current);
            if (wit_anc != wire_map.end())
                return wit_anc->second;
            std::string anc_parent;
            auto adot = ancestor_path.rfind('.');
            if (adot != std::string::npos) {
                anc_parent = ancestor_path.substr(0, adot);
                std::string anc_full = anc_parent + "." + current;
                it = output_map.find(anc_full);
                if (it != output_map.end())
                    return it->second;
            }
        }
    }

    // Last-resort fallback: walk every ancestor scope (current path with
    // the last segment chopped off, repeatedly) and try `<ancestor>.<sig>`
    // against the output_map. This catches cases where a port maps to a
    // bare signal name that lives several levels up the hierarchy --
    // notably the genfor + sub-module instance combination from
    // cdc_fifo_gray, where `i_sync` is in `gen_sync[i]` but the source
    // flop `wptr_q` lives at the enclosing module body's level.
    std::string ancestor = inst_path;
    while (true) {
        auto pos = ancestor.rfind('.');
        if (pos == std::string::npos) break;
        ancestor = ancestor.substr(0, pos);
        auto cand_it = output_map.find(ancestor + "." + current);
        if (cand_it != output_map.end())
            return cand_it->second;
    }

    return nullptr;
}

// Collect what drives nets and variables of the instance body as a whole:
// continuous assigns, net declaration assignments (`wire w = a ^ b;`) and
// the writes of always_comb / always_latch blocks. Every write of such a
// block counts, so `mix = '0; if (sel) mix = a ^ b;` reads a and b. A
// variable a block writes only in part (`bus[0] = a;`) is left to the
// bit-aware hierarchy walk below, which keeps its slices apart.
static void collectContinuousAssigns(const slang::ast::InstanceSymbol& inst, ContAssigns& cont_assigns) {
    auto add = [](ContAssign& entry, const slang::ast::Expression& value) {
        std::vector<std::string> signals;
        collectReferencedSignals(value, signals);
        for (auto& signal : signals)
            if (std::find(entry.signals.begin(), entry.signals.end(), signal) == entry.signals.end())
                entry.signals.push_back(std::move(signal));
        entry.values.push_back(&value);
    };
    ContAssigns comb;
    std::unordered_set<std::string> partial;
    for (auto& member : inst.body.members()) {
        if (member.kind == slang::ast::SymbolKind::ContinuousAssign) {
            const auto& assignRaw = member.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
            if (assignRaw.kind != slang::ast::ExpressionKind::Assignment)
                continue;
            const auto& assign_expr = assignRaw.as<slang::ast::AssignmentExpression>();
            if (assign_expr.left().kind != slang::ast::ExpressionKind::NamedValue)
                continue;
            add(cont_assigns[std::string(assign_expr.left().as<slang::ast::NamedValueExpression>().symbol.name)],
                assign_expr.right());
            continue;
        }
        if (member.kind == slang::ast::SymbolKind::Net) {
            const auto& net = member.as<slang::ast::NetSymbol>();
            if (const auto* init = net.getInitializer())
                add(cont_assigns[std::string(net.name)], *init);
            continue;
        }
        // always_comb / always_latch blocks behave like continuous assigns
        // for connectivity purposes, so propagation through the OpenTitan
        // prim_flop_2sync `always_comb d_o = d_i;` pattern works.
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            const auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysComb &&
                block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysLatch)
                continue;
            std::vector<AssignInfo> infos;
            collectAssignments(block.getBody(), infos);
            for (const auto& info : infos) {
                if (info.lhs_name.empty() || !info.value)
                    continue;
                if (info.target && (info.target->kind == slang::ast::ExpressionKind::ElementSelect ||
                                    info.target->kind == slang::ast::ExpressionKind::RangeSelect))
                    partial.insert(info.lhs_name);
                else
                    add(comb[info.lhs_name], *info.value);
            }
        }
    }
    // A continuous assign of the same name wins.
    for (auto& [name, entry] : comb)
        if (!partial.contains(name) && !cont_assigns.contains(name))
            cont_assigns.emplace(name, std::move(entry));
}

// ─── Bits of a signal ───
//
// Resolution follows bits where an expression names them: a reader of
// `bus[1]` is fed only by what drives bit 1 of `bus`, not by the drivers of
// its other slices.

namespace {

// Bits [lo, hi) of a value, counted from its least significant bit. hi is
// kAllBits for "up to the top" when svlens does not know the width (an
// unpacked array, a string).
constexpr int64_t kAllBits = std::numeric_limits<int64_t>::max();

struct BitRange {
    int64_t lo = 0;
    int64_t hi = kAllBits;
    bool empty() const { return lo >= hi; }
};

BitRange intersect(const BitRange& a, const BitRange& b) {
    return {std::max(a.lo, b.lo), std::min(a.hi, b.hi)};
}

// `bits` moved up by `delta`: where a part of one value lands in another.
BitRange shifted(const BitRange& bits, int64_t delta) {
    return {bits.lo + delta, bits.hi == kAllBits ? kAllBits : bits.hi + delta};
}

int64_t widthOf(const slang::ast::Type* type) {
    return type && type->isIntegral() ? static_cast<int64_t>(type->getBitWidth()) : kAllBits;
}

int64_t widthOf(const slang::ast::Expression& expr) {
    return widthOf(expr.type);
}

// A signal read or written: a variable, net or port of an instance, or a
// hierarchical reference by its path, and its bits.
struct SignalBits {
    const slang::ast::ValueSymbol* symbol = nullptr;
    std::string path;
    BitRange bits;
    bool exact = true; // false: a dynamic index or an unpacked element picks some of `bits`
    std::string name;  // collectReads only: the read's name, as referenceName gives it
};

std::optional<int32_t> constantIndex(const slang::ast::Expression& index) {
    const auto* value = index.getConstant();
    if (!value || !value->isInteger())
        return std::nullopt;
    return value->integer().as<int32_t>();
}

// The bits of `value` that the constant select `select` of it names.
std::optional<BitRange> selectedBits(const slang::ast::Expression& select, const slang::ast::Expression& value) {
    if (!value.type || !value.type->isIntegral() || !value.type->hasFixedRange())
        return std::nullopt;
    const auto range = value.type->getFixedRange();
    const int64_t element = widthOf(value) / static_cast<int64_t>(range.width());
    if (element <= 0)
        return std::nullopt;
    std::optional<int32_t> left;
    std::optional<int32_t> right;
    if (select.kind == slang::ast::ExpressionKind::ElementSelect) {
        left = right = constantIndex(select.as<slang::ast::ElementSelectExpression>().selector());
    } else {
        const auto& part = select.as<slang::ast::RangeSelectExpression>();
        const auto first = constantIndex(part.left());
        const auto second = constantIndex(part.right());
        if (!first || !second)
            return std::nullopt;
        switch (part.getSelectionKind()) {
            case slang::ast::RangeSelectionKind::Simple:
                left = first;
                right = second;
                break;
            case slang::ast::RangeSelectionKind::IndexedUp: // [base +: width]
                left = first;
                right = *first + *second - 1;
                break;
            case slang::ast::RangeSelectionKind::IndexedDown: // [base -: width]
                left = first;
                right = *first - *second + 1;
                break;
        }
    }
    if (!left || !right || !range.containsPoint(*left) || !range.containsPoint(*right))
        return std::nullopt;
    const int64_t low = std::min(range.translateIndex(*left), range.translateIndex(*right));
    const int64_t count = std::abs(static_cast<int64_t>(*left) - *right) + 1;
    return BitRange{low * element, (low + count) * element};
}

// The signal `expr` names, through selects and packed struct members, and
// its bits; nullopt for anything else, a constant included (parameters,
// type parameters and enum values, as in collectReferencedSignals).
std::optional<SignalBits> signalBits(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
        case EK::NamedValue:
        case EK::HierarchicalValue: {
            const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
            if (symbol.kind == slang::ast::SymbolKind::Parameter ||
                symbol.kind == slang::ast::SymbolKind::TypeParameter ||
                symbol.kind == slang::ast::SymbolKind::EnumValue)
                return std::nullopt;
            SignalBits signal;
            if (expr.kind == EK::HierarchicalValue)
                signal.path = symbol.getHierarchicalPath();
            else
                signal.symbol = &symbol;
            signal.bits = {0, widthOf(expr)};
            return signal;
        }
        case EK::MemberAccess: {
            const auto& access = expr.as<slang::ast::MemberAccessExpression>();
            auto signal = signalBits(access.value());
            if (!signal)
                return std::nullopt;
            // A packed struct member is a fixed part of the struct's bits.
            if (signal->exact && access.member.kind == slang::ast::SymbolKind::Field &&
                widthOf(access.value()) != kAllBits && widthOf(expr) != kAllBits) {
                const auto lo =
                    signal->bits.lo + static_cast<int64_t>(access.member.as<slang::ast::FieldSymbol>().bitOffset);
                signal->bits = {lo, lo + widthOf(expr)};
            } else {
                signal->exact = false;
            }
            return signal;
        }
        case EK::ElementSelect:
        case EK::RangeSelect: {
            const auto& value = expr.kind == EK::ElementSelect ? expr.as<slang::ast::ElementSelectExpression>().value()
                                                               : expr.as<slang::ast::RangeSelectExpression>().value();
            auto signal = signalBits(value);
            if (!signal)
                return std::nullopt;
            const auto part = signal->exact ? selectedBits(expr, value) : std::nullopt;
            if (part)
                signal->bits = shifted(*part, signal->bits.lo);
            else
                signal->exact = false;
            return signal;
        }
        default:
            return std::nullopt;
    }
}

// The name collectReferencedSignals gives a read: a signal's name, a
// hierarchical reference's path or a struct member's path (`pair.lo`); a
// select takes the name of what it selects from. Empty when it gives none.
std::string referenceName(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
        case EK::NamedValue:
            return std::string(expr.as<slang::ast::NamedValueExpression>().symbol.name);
        case EK::HierarchicalValue:
            return expr.as<slang::ast::HierarchicalValueExpression>().symbol.getHierarchicalPath();
        case EK::MemberAccess: {
            const auto& access = expr.as<slang::ast::MemberAccessExpression>();
            const auto inner = access.value().kind;
            if (inner != EK::NamedValue && inner != EK::HierarchicalValue && inner != EK::MemberAccess)
                return {};
            auto base = referenceName(access.value());
            return base.empty() ? std::string{} : base + "." + std::string(access.member.name);
        }
        case EK::ElementSelect:
            return referenceName(expr.as<slang::ast::ElementSelectExpression>().value());
        case EK::RangeSelect:
            return referenceName(expr.as<slang::ast::RangeSelectExpression>().value());
        default:
            return {};
    }
}

// Every signal `expr` reads and the bits it names. As in
// collectReferencedSignals, the index of a dynamic select is not a read.
void collectReads(const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
        case EK::NamedValue:
        case EK::HierarchicalValue:
        case EK::MemberAccess:
        case EK::ElementSelect:
        case EK::RangeSelect:
            if (auto signal = signalBits(expr)) {
                signal->name = referenceName(expr);
                reads.push_back(std::move(*signal));
            }
            else if (expr.kind == EK::MemberAccess)
                collectReads(expr.as<slang::ast::MemberAccessExpression>().value(), reads);
            else if (expr.kind == EK::ElementSelect)
                collectReads(expr.as<slang::ast::ElementSelectExpression>().value(), reads);
            else if (expr.kind == EK::RangeSelect)
                collectReads(expr.as<slang::ast::RangeSelectExpression>().value(), reads);
            return;
        case EK::UnaryOp:
            collectReads(expr.as<slang::ast::UnaryExpression>().operand(), reads);
            return;
        case EK::BinaryOp: {
            const auto& binary = expr.as<slang::ast::BinaryExpression>();
            collectReads(binary.left(), reads);
            collectReads(binary.right(), reads);
            return;
        }
        case EK::ConditionalOp: {
            const auto& conditional = expr.as<slang::ast::ConditionalExpression>();
            for (const auto& condition : conditional.conditions)
                collectReads(*condition.expr, reads);
            collectReads(conditional.left(), reads);
            collectReads(conditional.right(), reads);
            return;
        }
        case EK::Concatenation:
            for (const auto* operand : expr.as<slang::ast::ConcatenationExpression>().operands())
                if (operand)
                    collectReads(*operand, reads);
            return;
        case EK::Replication:
            collectReads(expr.as<slang::ast::ReplicationExpression>().concat(), reads);
            return;
        case EK::Conversion:
            collectReads(expr.as<slang::ast::ConversionExpression>().operand(), reads);
            return;
        case EK::Call:
            for (const auto* arg : callReads(expr.as<slang::ast::CallExpression>()))
                if (arg)
                    collectReads(*arg, reads);
            return;
        default:
            return;
    }
}

// The signals feeding bits `want` of `expr`'s value. Selects, packed struct
// members, concatenations, replications and conversions pass bits on
// unchanged; any other expression reading a signal is logic: it sets
// `logic` and reads every bit it names. A constant feeds nothing.
void feedingBits(const slang::ast::Expression& expr, BitRange want, std::vector<SignalBits>& reads, bool& logic) {
    using EK = slang::ast::ExpressionKind;
    want = intersect(want, {0, widthOf(expr)});
    if (want.empty())
        return;
    switch (expr.kind) {
        case EK::NamedValue:
        case EK::HierarchicalValue:
        case EK::MemberAccess:
        case EK::ElementSelect:
        case EK::RangeSelect:
            if (auto signal = signalBits(expr)) {
                if (signal->exact)
                    signal->bits = intersect(shifted(want, signal->bits.lo), signal->bits);
                else
                    logic = true; // a dynamic index picks the bits: a multiplexer
                signal->name = referenceName(expr);
                reads.push_back(std::move(*signal));
                return;
            }
            break;
        case EK::Concatenation: {
            const auto operands = expr.as<slang::ast::ConcatenationExpression>().operands();
            if (std::any_of(operands.begin(), operands.end(),
                            [](const auto* operand) { return !operand || widthOf(*operand) == kAllBits; }))
                break;
            // In source order; the last operand holds the least significant bits.
            int64_t offset = 0;
            for (const auto* operand : operands)
                offset += widthOf(*operand);
            for (const auto* operand : operands) {
                offset -= widthOf(*operand);
                feedingBits(*operand, shifted(want, -offset), reads, logic);
            }
            return;
        }
        case EK::Replication:
            // Every copy holds all bits of the replicated value.
            feedingBits(expr.as<slang::ast::ReplicationExpression>().concat(), {}, reads, logic);
            return;
        case EK::Conversion: {
            const auto& operand = expr.as<slang::ast::ConversionExpression>().operand();
            const auto width = widthOf(operand);
            if (width == kAllBits || widthOf(expr) == kAllBits)
                break;
            // Bits past the operand's width are a zero or a sign extension.
            feedingBits(operand, want, reads, logic);
            if (want.hi > width && operand.type->isSigned())
                feedingBits(operand, {width - 1, width}, reads, logic);
            return;
        }
        default:
            break;
    }
    const auto before = reads.size();
    collectReads(expr, reads);
    logic |= reads.size() > before;
}

std::vector<BitRange> merged(std::vector<BitRange> ranges) {
    std::sort(ranges.begin(), ranges.end(), [](const BitRange& a, const BitRange& b) { return a.lo < b.lo; });
    std::vector<BitRange> result;
    for (const auto& range : ranges) {
        if (!result.empty() && range.lo <= result.back().hi)
            result.back().hi = std::max(result.back().hi, range.hi);
        else
            result.push_back(range);
    }
    return result;
}

// The bits that `values` read of `name` (a signal, or a struct member path
// such as `pair.lo`, counted in the bits of `pair`), merged; every bit when
// they read none under that name.
std::vector<BitRange> readRanges(const std::vector<const slang::ast::Expression*>& values, const std::string& name) {
    std::vector<BitRange> ranges;
    for (const auto* value : values) {
        if (!value)
            continue;
        std::vector<SignalBits> reads;
        collectReads(*value, reads);
        for (const auto& read : reads)
            if (read.name == name)
                ranges.push_back(read.bits);
    }
    if (ranges.empty())
        return {BitRange{}};
    return merged(std::move(ranges));
}

// The bits of `name` (named as in readRanges) feeding bits `wanted` of the
// value of `values`, the writes of one net, merged: none when it feeds none
// of them, and every bit when `values` read nothing under that name.
std::vector<BitRange> feedRanges(const std::vector<const slang::ast::Expression*>& values, const std::string& name,
                                 const std::vector<BitRange>& wanted) {
    std::vector<SignalBits> reads;
    bool logic = false;
    for (const auto* value : values)
        if (value)
            for (const auto& want : wanted)
                feedingBits(*value, want, reads, logic);
    std::vector<BitRange> ranges;
    for (const auto& read : reads)
        if (read.name == name)
            ranges.push_back(read.bits);
    if (!ranges.empty())
        return merged(std::move(ranges));
    reads.clear();
    for (const auto* value : values)
        if (value)
            collectReads(*value, reads);
    const bool named = std::any_of(reads.begin(), reads.end(), [&](const SignalBits& read) { return read.name == name; });
    return named ? std::vector<BitRange>{} : std::vector<BitRange>{BitRange{}};
}

} // namespace

// ─── Resolution through the elaborated instance hierarchy ───
//
// The name maps above follow a signal through plain port connections,
// single-source aliases and child outputs that are flops (or one alias of a
// flop). A crossing can also pass through logic at a module boundary: an
// expression on an input port (`.i_data(data ^ key)`), an assign with several
// sources in an ancestor, or logic driving a child's output port. When the
// maps find no flop for a signal, resolveThroughHierarchy walks the
// elaborated instances themselves, by declaration (a net of one generate
// block is not a same-named net of another) and by bits.

namespace {

// One driver of some bits of a net or variable of an instance: an assign, a
// write in a combinational always block, a net declaration assignment, or a
// child instance's output port.
struct Driver {
    BitRange target;          // the bits of the net it drives
    bool exact = true;        // false: a dynamic index picks which of `target`
    int64_t offset = 0;       // where `target` starts in the value driven (an LHS concatenation splits one)
    int64_t width = kAllBits; // the width of the part of the LHS driving `target`
    bool logic = false;       // a compound assignment (`x |= y`) computes its value
    const slang::ast::Expression* value = nullptr;     // an assign: the value it writes
    const slang::ast::InstanceSymbol* child = nullptr; // a child output: the child,
    const slang::ast::ValueSymbol* port = nullptr;     // the port's net or variable inside it,
    std::string child_path;                            // and the child's path below the instance
};

// Facts about one instance that do not depend on its hierarchical path.
struct InstanceFacts {
    std::unordered_map<const slang::ast::Symbol*, std::vector<Driver>> drivers;
    // Input port (its net or variable) -> its connection in the instantiating scope.
    std::unordered_map<const slang::ast::Symbol*, const slang::ast::Expression*> inputs;
    // The body and its generate blocks -> path below the instance, and back.
    std::unordered_map<const slang::ast::Scope*, std::string> scope_paths;
    std::unordered_map<std::string, const slang::ast::Scope*> scopes;
};
using InstanceFactsCache = std::unordered_map<const slang::ast::InstanceSymbol*, InstanceFacts>;

// The instance being walked and the one instantiating it.
struct InstanceFrame {
    const slang::ast::InstanceSymbol& inst;
    std::string path;
    const InstanceFrame* parent = nullptr;
};

// Records that `lhs` takes the bits of what `source` drives from `offset`
// up, splitting an LHS concatenation into its operands.
void addDriver(const slang::ast::Expression& lhs, int64_t offset, const Driver& source, InstanceFacts& facts) {
    if (lhs.kind == slang::ast::ExpressionKind::Concatenation) {
        const auto operands = lhs.as<slang::ast::ConcatenationExpression>().operands();
        const bool sized = std::none_of(operands.begin(), operands.end(), [](const auto* operand) {
            return !operand || widthOf(*operand) == kAllBits;
        });
        if (sized)
            for (const auto* operand : operands)
                offset += widthOf(*operand);
        // In source order; the last operand takes the least significant bits.
        for (const auto* operand : operands) {
            if (!operand)
                continue;
            if (sized) {
                offset -= widthOf(*operand);
                addDriver(*operand, offset, source, facts);
            } else {
                // Without every width the split is unknown: each operand may
                // take any bit of the value.
                Driver anywhere = source;
                anywhere.exact = false;
                addDriver(*operand, 0, anywhere, facts);
            }
        }
        return;
    }
    const auto target = signalBits(lhs);
    if (!target || !target->symbol)
        return;
    Driver driver = source;
    driver.target = target->bits;
    driver.exact = source.exact && target->exact;
    driver.offset = offset;
    driver.width = widthOf(lhs);
    facts.drivers[target->symbol].push_back(std::move(driver));
}

class DriverCollector : public slang::ast::ASTVisitor<DriverCollector, true, true> {
public:
    explicit DriverCollector(InstanceFacts& facts) : facts_(facts) {}

    void handle(const slang::ast::AssignmentExpression& assign) {
        Driver source;
        source.value = &assign.right();
        source.logic = assign.isCompound();
        addDriver(assign.left(), 0, source, facts_);
    }

private:
    InstanceFacts& facts_;
};

bool levelSensitive(const slang::ast::TimingControl& timing) {
    using TK = slang::ast::TimingControlKind;
    switch (timing.kind) {
        case TK::ImplicitEvent:
            return true;
        case TK::SignalEvent:
            return timing.as<slang::ast::SignalEventControl>().edge == slang::ast::EdgeKind::None;
        case TK::EventList:
            for (const auto* event : timing.as<slang::ast::EventListControl>().events)
                if (!event || !levelSensitive(*event))
                    return false;
            return true;
        default:
            return false;
    }
}

// The combinational drivers and child output connections of `scope` and
// the generate blocks inside it.
void collectScopeFacts(const slang::ast::Scope& scope, const std::string& rel_path, InstanceFacts& facts) {
    using SK = slang::ast::SymbolKind;
    facts.scope_paths.emplace(&scope, rel_path);
    facts.scopes.emplace(rel_path, &scope);
    for (const auto& member : scope.members()) {
        switch (member.kind) {
            case SK::ContinuousAssign: {
                DriverCollector collector(facts);
                member.as<slang::ast::ContinuousAssignSymbol>().getAssignment().visit(collector);
                break;
            }
            case SK::Net: {
                // A net declaration assignment drives the net continuously.
                const auto& net = member.as<slang::ast::NetSymbol>();
                if (const auto* init = net.getInitializer()) {
                    Driver driver;
                    driver.target = {0, widthOf(&net.getType())};
                    driver.width = driver.target.hi;
                    driver.value = init;
                    facts.drivers[&net].push_back(std::move(driver));
                }
                break;
            }
            case SK::ProceduralBlock: {
                const auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
                using PK = slang::ast::ProceduralBlockKind;
                const auto& body = block.getBody();
                const bool combinational =
                    block.procedureKind == PK::AlwaysComb || block.procedureKind == PK::AlwaysLatch ||
                    (block.procedureKind == PK::Always && body.kind == slang::ast::StatementKind::Timed &&
                     levelSensitive(body.as<slang::ast::TimedStatement>().timing));
                if (combinational) {
                    DriverCollector collector(facts);
                    body.visit(collector);
                }
                break;
            }
            case SK::Instance: {
                const auto& child = member.as<slang::ast::InstanceSymbol>();
                Driver source;
                source.child = &child;
                source.child_path = rel_path + "." + std::string(child.name);
                for (const auto* conn : child.getPortConnections()) {
                    if (!conn || conn->port.kind != SK::Port)
                        continue;
                    const auto& port = conn->port.as<slang::ast::PortSymbol>();
                    if (port.direction != slang::ast::ArgumentDirection::Out || !port.internalSymbol ||
                        !slang::ast::ValueSymbol::isKind(port.internalSymbol->kind))
                        continue;
                    const auto* expr = conn->getExpression();
                    if (!expr || expr->kind != slang::ast::ExpressionKind::Assignment)
                        continue;
                    // slang models an output connection as `net = port`.
                    source.port = &port.internalSymbol->as<slang::ast::ValueSymbol>();
                    addDriver(expr->as<slang::ast::AssignmentExpression>().left(), 0, source, facts);
                }
                break;
            }
            case SK::GenerateBlock: {
                const auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
                if (gen.isUninstantiated)
                    break;
                const auto name = gen.getExternalName();
                collectScopeFacts(gen, name.empty() ? rel_path : rel_path + "." + name, facts);
                break;
            }
            case SK::GenerateBlockArray: {
                const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
                for (const auto* entry : array.entries) {
                    if (!entry || entry->isUninstantiated)
                        continue;
                    auto name = entry->getExternalName();
                    if (name.empty())
                        name = std::string(array.name);
                    collectScopeFacts(*entry, rel_path + "." + name, facts);
                }
                break;
            }
            default:
                break;
        }
    }
}

InstanceFacts collectInstanceFacts(const slang::ast::InstanceSymbol& inst) {
    InstanceFacts facts;
    for (const auto* conn : inst.getPortConnections()) {
        if (!conn || conn->port.kind != slang::ast::SymbolKind::Port)
            continue;
        const auto& port = conn->port.as<slang::ast::PortSymbol>();
        if (port.direction != slang::ast::ArgumentDirection::In || !port.internalSymbol)
            continue;
        if (const auto* expr = conn->getExpression())
            facts.inputs.emplace(port.internalSymbol, expr);
    }
    collectScopeFacts(inst.body, "", facts);
    return facts;
}

// The flops feeding a signal, and whether logic lies between any of them
// and the signal.
struct Feed {
    std::vector<FFNode*> flops;
    bool logic = false;
};

// Adds what feeds a signal reached on the way, `through_logic` when logic
// lies between the two.
void addFeed(Feed& into, const Feed& from, bool through_logic) {
    if (from.flops.empty())
        return;
    for (auto* ff : from.flops)
        if (std::find(into.flops.begin(), into.flops.end(), ff) == into.flops.end())
            into.flops.push_back(ff);
    into.logic |= through_logic || from.logic;
}

// A resolution, kept for the rest of the run once final.
struct WalkEntry {
    Feed feed;
    size_t depth = 0;
    bool done = false;
};
using WalkMemo = std::unordered_map<std::string, WalkEntry>;

thread_local const InstanceFrame* g_instance_frame = nullptr;
thread_local InstanceFactsCache* g_instance_facts = nullptr;
thread_local WalkMemo* g_walk_memo = nullptr;

// Resolves signals through the instance hierarchy, depth first on a stack of
// its own, so a long chain of assigns does not deepen the call stack. Each
// (instance, signal, bits) is resolved once per run and kept, except while
// it lies on a combinational loop through a signal still being resolved
// (Tarjan-style: only the loop's first signal is kept). A resolution stops
// taking up new signals after kMaxExpansions; what it found before is kept
// as final.
class HierarchyWalk {
public:
    HierarchyWalk(const std::unordered_map<std::string, FFNode*>& output_map, WalkMemo& memo,
                  InstanceFactsCache& facts)
        : output_map_(output_map), memo_(memo), facts_(facts) {}

    // Bits `bits` of `name` as read in `scope` (a generate path, empty for
    // the body) of `frame`'s instance. A struct member's path (`pair.lo`,
    // with `bits` counted in `pair`) starts at a signal of the scope; any
    // other name with a dot is a hierarchical reference, naming its flop.
    Feed resolveName(const InstanceFrame& frame, const std::string& scope, const std::string& name,
                     const BitRange& bits) {
        const auto dot = name.find('.');
        if (const auto* symbol = lookup(frame, scope, name.substr(0, dot)))
            return resolve(frame, SignalBits{symbol, {}, bits});
        Feed feed;
        if (dot != std::string::npos)
            if (auto it = output_map_.find(name); it != output_map_.end())
                feed.flops.push_back(it->second);
        return feed;
    }

private:
    static constexpr size_t kMaxExpansions = 100000;
    static constexpr size_t kNoLoop = std::numeric_limits<size_t>::max();

    // A signal to resolve for the one being resolved, and whether logic lies
    // between the two.
    struct Pending {
        const InstanceFrame* frame;
        SignalBits signal;
        bool logic = false;
    };

    // A signal being resolved: what it found so far and what is left.
    struct Task {
        std::string key;
        Feed feed;
        std::vector<Pending> pending;
        size_t next = 0;
        size_t low = kNoLoop; // the lowest depth of a signal still being resolved that it reaches
    };

    const InstanceFacts& factsOf(const slang::ast::InstanceSymbol& inst) {
        auto it = facts_.find(&inst);
        if (it == facts_.end())
            it = facts_.emplace(&inst, collectInstanceFacts(inst)).first;
        return it->second;
    }

    // The net or variable `name` names in `scope` of `frame`'s instance or a
    // scope enclosing it there; null for anything else.
    const slang::ast::ValueSymbol* lookup(const InstanceFrame& frame, const std::string& scope,
                                          const std::string& name) {
        const auto& facts = factsOf(frame.inst);
        for (std::string at = scope;;) {
            if (const auto it = facts.scopes.find(at); it != facts.scopes.end()) {
                if (const auto* symbol = it->second->find(name)) {
                    if (symbol->kind == slang::ast::SymbolKind::Port)
                        symbol = symbol->as<slang::ast::PortSymbol>().internalSymbol;
                    if (!symbol || !slang::ast::ValueSymbol::isKind(symbol->kind))
                        return nullptr;
                    return &symbol->as<slang::ast::ValueSymbol>();
                }
            }
            if (at.empty())
                return nullptr;
            at.erase(at.rfind('.'));
        }
    }

    static std::string keyOf(const InstanceFrame& frame, const SignalBits& signal) {
        std::string key = frame.path;
        key += '\n';
        key += signal.symbol ? std::to_string(reinterpret_cast<std::uintptr_t>(signal.symbol)) : signal.path;
        key += '\n';
        key += std::to_string(signal.bits.lo);
        key += ':';
        key += std::to_string(signal.bits.hi);
        return key;
    }

    Feed resolve(const InstanceFrame& frame, const SignalBits& signal) {
        Feed result;
        size_t result_low = kNoLoop;
        std::deque<Task> stack; // growing it keeps references to its tasks
        visit(Pending{&frame, signal}, result, result_low, stack);
        while (!stack.empty()) {
            auto& task = stack.back();
            if (task.next < task.pending.size()) {
                const auto pending = task.pending[task.next++];
                visit(pending, task.feed, task.low, stack);
                continue;
            }
            const size_t depth = stack.size() - 1;
            Task done = std::move(task);
            stack.pop_back();
            Feed& into = stack.empty() ? result : stack.back().feed;
            size_t& into_low = stack.empty() ? result_low : stack.back().low;
            const bool logic = !stack.empty() && stack.back().pending[stack.back().next - 1].logic;
            if (const auto entry = memo_.find(done.key); done.low >= depth) {
                entry->second.feed = done.feed;
                entry->second.done = true;
            } else {
                // On a loop through a signal below it on the stack: resolved
                // anew when reached again.
                memo_.erase(entry);
                into_low = std::min(into_low, done.low);
            }
            addFeed(into, done.feed, logic);
        }
        return result;
    }

    // Takes up `pending` for the signal whose feed is `into`: a kept
    // resolution, a loop back to a signal still being resolved, or a new
    // task on the stack.
    void visit(const Pending& pending, Feed& into, size_t& into_low, std::deque<Task>& stack) {
        auto key = keyOf(*pending.frame, pending.signal);
        if (const auto found = memo_.find(key); found != memo_.end()) {
            if (found->second.done)
                addFeed(into, found->second.feed, pending.logic);
            else
                into_low = std::min(into_low, found->second.depth);
            return;
        }
        if (expansions_ >= kMaxExpansions)
            return;
        ++expansions_;
        memo_[key].depth = stack.size();
        Task task;
        task.key = std::move(key);
        expand(*pending.frame, pending.signal, task);
        stack.push_back(std::move(task));
    }

    // The flop `signal` is, or the signals feeding it.
    void expand(const InstanceFrame& frame, const SignalBits& signal, Task& task) {
        if (!signal.symbol) {
            if (auto it = output_map_.find(signal.path); it != output_map_.end())
                task.feed.flops.push_back(it->second);
            return;
        }
        const auto& symbol = *signal.symbol;
        const auto& facts = factsOf(frame.inst);
        // The generate scope declaring the signal; none: not of this instance.
        auto declared = facts.scope_paths.end();
        for (const auto* scope = symbol.getParentScope(); scope && declared == facts.scope_paths.end();
             scope = scope->asSymbol().getParentScope())
            declared = facts.scope_paths.find(scope);
        if (declared == facts.scope_paths.end())
            return;
        if (auto it = output_map_.find(frame.path + declared->second + "." + std::string(symbol.name));
            it != output_map_.end()) {
            task.feed.flops.push_back(it->second);
            return;
        }
        const auto bits = intersect(signal.bits, {0, widthOf(&symbol.getType())});
        if (bits.empty())
            return;

        // A driven net takes the drivers of the bits read: child outputs,
        // assigns and combinational writes.
        if (const auto drivers = facts.drivers.find(&symbol); drivers != facts.drivers.end()) {
            std::vector<const Driver*> active;
            for (const auto& driver : drivers->second)
                if (!intersect(bits, driver.target).empty())
                    active.push_back(&driver);
            for (const auto* driver : active) {
                // Another driver of some of the same bits makes a multiplexer.
                bool logic = driver->logic || !driver->exact;
                for (const auto* other : active)
                    logic |= other != driver && !intersect(intersect(driver->target, other->target), bits).empty();
                const auto value_bits =
                    driver->exact
                        ? shifted(intersect(bits, driver->target), driver->offset - driver->target.lo)
                        : BitRange{driver->offset, driver->width == kAllBits ? kAllBits : driver->offset + driver->width};
                if (driver->child) {
                    const auto& child = frames_.emplace_back(*driver->child, frame.path + driver->child_path, &frame);
                    task.pending.push_back(Pending{&child, SignalBits{driver->port, {}, value_bits}, logic});
                    continue;
                }
                std::vector<SignalBits> reads;
                feedingBits(*driver->value, value_bits, reads, logic);
                for (auto& read : reads)
                    task.pending.push_back(Pending{&frame, std::move(read), logic});
            }
            return;
        }

        // An input port takes its connection in the instantiating scope.
        if (const auto input = facts.inputs.find(&symbol); input != facts.inputs.end() && frame.parent) {
            std::vector<SignalBits> reads;
            bool logic = false;
            feedingBits(*input->second, bits, reads, logic);
            for (auto& read : reads)
                task.pending.push_back(Pending{frame.parent, std::move(read), logic});
        }
    }

    const std::unordered_map<std::string, FFNode*>& output_map_;
    WalkMemo& memo_;
    InstanceFactsCache& facts_;
    std::deque<InstanceFrame> frames_; // the child instances entered, kept while the walk runs
    size_t expansions_ = 0;
};

// Enters an instance for the hierarchy walk while its edges are collected.
class InstanceFrameScope {
public:
    InstanceFrameScope(const slang::ast::InstanceSymbol& inst, const std::string& path)
        : frame_{inst, path, g_instance_frame}, saved_(g_instance_frame) {
        g_instance_frame = &frame_;
    }
    ~InstanceFrameScope() { g_instance_frame = saved_; }
    InstanceFrameScope(const InstanceFrameScope&) = delete;
    InstanceFrameScope& operator=(const InstanceFrameScope&) = delete;

private:
    InstanceFrame frame_;
    const InstanceFrame* saved_;
};

} // namespace

// The flops feeding bits `ranges` of `sig_name`, read at `scope_path` (the
// instance being walked or a generate block inside it), found by walking the
// instance hierarchy (see above). Sets has_comb when the path goes through
// logic.
static void resolveThroughHierarchy(const std::string& sig_name, const std::string& scope_path,
                                    const std::vector<BitRange>& ranges,
                                    const std::unordered_map<std::string, FFNode*>& output_map,
                                    std::vector<FFNode*>& result, bool& has_comb) {
    const auto* frame = g_instance_frame;
    if (!frame || !g_instance_facts || !g_walk_memo || !scope_path.starts_with(frame->path))
        return;
    const auto scope = scope_path.substr(frame->path.size());
    if (!scope.empty() && scope.front() != '.')
        return;
    HierarchyWalk walk(output_map, *g_walk_memo, *g_instance_facts);
    for (const auto& bits : ranges) {
        const auto feed = walk.resolveName(*frame, scope, sig_name, bits);
        for (auto* ff : feed.flops)
            if (std::find(result.begin(), result.end(), ff) == result.end())
                result.push_back(ff);
        has_comb |= feed.logic;
    }
}

// Resolve a signal name through continuous assigns to find underlying FF sources.
// Returns all FF sources reachable through combinational logic.
// Sets has_comb to true if resolution went through a continuous assign.
// `ranges` are the bits of `sig_name` read (one range of every bit when the
// reader names the whole signal): an assign's operand feeding none of them
// (`w[0]` of `assign w = {a, b};`) is no source.
static void resolveToFFs(
    const std::string& sig_name,
    const std::vector<BitRange>& ranges,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, std::string>& port_map,
    const std::unordered_map<std::string, FFNode*>& wire_map,
    const ContAssigns& cont_assigns,
    std::vector<FFNode*>& result,
    bool& has_comb,
    int depth = 0,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain = {})
{
    // Round 34 Lint-2 fix: surface deep-hierarchy bailouts instead of
    // silently dropping resolution. Cap is set to 10 because realistic
    // SV designs almost always resolve within depth 6-8 (parent module
    // + 2-3 generate levels + submodule); depth >10 indicates either
    // pathological recursion or a real design we should investigate.
    // Once-per-process stderr warning so CI logs surface the bailout
    // without flooding output on every miss.
    if (depth > 10) {
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true)) {
            std::cerr << "svlens cdc: warning: hierarchical-name "
                      << "resolution exceeded depth 10 for '"
                      << sig_name << "' (further bailouts silenced; "
                      << "run with depth-bounded RTL or report a fixture)\n";
        }
        return;
    }

    // Try direct FF lookup first
    FFNode* ff = findFFByName(sig_name, inst_path, output_map, port_map, wire_map,
                              parent_port_chain);
    if (ff) {
        if (std::find(result.begin(), result.end(), ff) == result.end())
            result.push_back(ff);
        return;
    }

    // Try resolving through continuous assigns
    auto it = cont_assigns.find(sig_name);
    if (it != cont_assigns.end()) {
        has_comb = true;
        for (auto& rhs : it->second.signals) {
            const auto rhs_ranges = feedRanges(it->second.values, rhs, ranges);
            if (rhs_ranges.empty())
                continue;
            resolveToFFs(rhs, rhs_ranges, inst_path, output_map, port_map, wire_map,
                         cont_assigns, result, has_comb, depth + 1, parent_port_chain);
        }
        return;
    }

    // Neither a flop the name maps find nor a local assign: follow the
    // signal through port connections, ancestor assigns and child outputs.
    resolveThroughHierarchy(sig_name, inst_path, ranges, output_map, result, has_comb);
}

// Recursive: process an instance and its children for FF-to-FF edges
// Forward declaration: walk a Scope (InstanceBody, GenerateBlockSymbol, ...)
// looking for procedural blocks and recursing into nested generate blocks.
// Reuses the surrounding instance's port_map / wire_map / cont_assigns since
// generate blocks share scope with their enclosing module body.
static void processScopeForEdges(
    const slang::ast::Scope& scope,
    const slang::ast::InstanceSymbol& enclosing_inst,
    const std::string& path_prefix,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& combined_wire_map,
    std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain,
    const std::unordered_map<std::string, std::string>& enclosing_port_map,
    const ContAssigns& cont_assigns);

static void processGenerateBlocks(
    const slang::ast::Scope& scope,
    const slang::ast::InstanceSymbol& enclosing_inst,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& combined_wire_map,
    std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain,
    const std::unordered_map<std::string, std::string>& enclosing_port_map,
    const ContAssigns& cont_assigns)
{
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated) continue;
            std::string gen_name = gen.getExternalName();
            std::string gen_path = inst_path;
            if (!gen_name.empty())
                gen_path = inst_path + "." + gen_name;
            processScopeForEdges(gen, enclosing_inst, gen_path, output_map,
                                 combined_wire_map, edges, parent_port_chain,
                                 enclosing_port_map, cont_assigns);
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (!entry || entry->isUninstantiated) continue;
                std::string entry_name = entry->getExternalName();
                if (entry_name.empty())
                    entry_name = std::string(arr.name);
                std::string entry_path = inst_path + "." + entry_name;
                processScopeForEdges(*entry, enclosing_inst, entry_path,
                                     output_map, combined_wire_map, edges,
                                     parent_port_chain, enclosing_port_map,
                                     cont_assigns);
            }
        }
    }
}

static void processInstanceEdges(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& parent_wire_map,
    std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain);

static void processScopeForEdges(
    const slang::ast::Scope& scope,
    const slang::ast::InstanceSymbol& enclosing_inst,
    const std::string& path_prefix,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& combined_wire_map,
    std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain,
    const std::unordered_map<std::string, std::string>& enclosing_port_map,
    const ContAssigns& cont_assigns)
{
    for (auto& body_member : scope.members()) {
        // Module instances inside a generate block must still be walked
        // so their cross-clock crossings are reported. The `i_sync` inside
        // `for (genvar i = 0; i < N; i++) begin : g sync u_sync (...); end`
        // is the canonical example.
        if (body_member.kind == slang::ast::SymbolKind::Instance) {
            auto& child = body_member.as<slang::ast::InstanceSymbol>();
            std::string child_path = path_prefix + "." + std::string(child.name);
            auto child_chain = parent_port_chain;
            child_chain.emplace_back(enclosing_port_map,
                                     enclosing_inst.body.name.empty()
                                         ? path_prefix
                                         : path_prefix);
            // Push the enclosing scope's cont_assigns so the child can
            // chase ancestor always_comb / assign renames during port
            // resolution. Round 34 CDC-3 fix: surface depth-cap drifts
            // before they OOM on pathological generators (deeply
            // nested generate-for or recursive submodule patterns).
            constexpr size_t kMaxParentChain = 32;
            if (g_parent_cont_chain.size() >= kMaxParentChain) {
                static std::atomic<bool> warned{false};
                if (!warned.exchange(true)) {
                    std::cerr << "svlens cdc: warning: parent-context "
                              << "chain depth >= " << kMaxParentChain
                              << " in connectivity recursion; deeper "
                              << "ancestor renames will be skipped\n";
                }
            } else {
                g_parent_cont_chain.push_back(&cont_assigns);
                processInstanceEdges(child, child_path, output_map,
                                     combined_wire_map, edges, child_chain);
                g_parent_cont_chain.pop_back();
            }
            continue;
        }

        if (body_member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = body_member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;
            auto& body = block.getBody();
            std::vector<AssignInfo> assignments;
            collectAssignments(body, assignments);

            for (auto& assign : assignments) {
                FFNode* dest = findFFByName(assign.lhs_name, path_prefix,
                                            output_map, enclosing_port_map,
                                            combined_wire_map, parent_port_chain);
                if (!dest) continue;
                for (auto& rhs_sig : assign.rhs_signals) {
                    FFNode* source = findFFByName(rhs_sig, path_prefix,
                                                  output_map, enclosing_port_map,
                                                  combined_wire_map,
                                                  parent_port_chain);
                    if (source && source != dest) {
                        FFEdge edge;
                        edge.source = source;
                        edge.dest = dest;
                        edge.comb_path = assign.rhs_signals;
                        edges.push_back(edge);
                    } else if (!source) {
                        std::vector<FFNode*> resolved;
                        bool has_comb = false;
                        resolveToFFs(rhs_sig, readRanges({assign.value}, rhs_sig), path_prefix, output_map,
                                     enclosing_port_map, combined_wire_map,
                                     cont_assigns, resolved, has_comb, 0,
                                     parent_port_chain);
                        for (auto* src : resolved) {
                            if (src && src != dest) {
                                FFEdge edge;
                                edge.source = src;
                                edge.dest = dest;
                                edge.comb_path = assign.rhs_signals;
                                edge.has_comb_logic = has_comb;
                                edges.push_back(edge);
                            }
                        }
                    }
                }
            }
        }
    }
    // Recurse into nested generate blocks.
    processGenerateBlocks(scope, enclosing_inst, path_prefix, output_map,
                          combined_wire_map, edges, parent_port_chain,
                          enclosing_port_map, cont_assigns);
}

static void processInstanceEdges(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& parent_wire_map,
    std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain = {})
{
    const InstanceFrameScope frame(inst, inst_path);

    // Build port map for this instance (port_name -> actual_signal in parent)
    auto port_map = buildPortMap(inst);

    // Build wire-to-FF map for wires in this instance's scope
    std::unordered_map<std::string, FFNode*> wire_map;
    buildWireToFFMap(inst, inst_path, output_map, wire_map);

    // Merge parent wire map for port resolution
    // (parent_wire_map is used when resolving port signals to wires in grandparent)
    std::unordered_map<std::string, FFNode*> combined_wire_map = parent_wire_map;
    for (auto& [k, v] : wire_map)
        combined_wire_map[k] = v;

    // Collect continuous assigns for combinational path resolution
    ContAssigns cont_assigns;
    collectContinuousAssigns(inst, cont_assigns);

    for (auto& body_member : inst.body.members()) {
        if (body_member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = body_member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;

            auto& body = block.getBody();
            std::vector<AssignInfo> assignments;
            collectAssignments(body, assignments);

            for (auto& assign : assignments) {
                FFNode* dest = findFFByName(assign.lhs_name, inst_path,
                                            output_map, port_map, combined_wire_map,
                                            parent_port_chain);
                if (!dest) continue;

                for (auto& rhs_sig : assign.rhs_signals) {
                    // First try direct FF lookup
                    FFNode* source = findFFByName(rhs_sig, inst_path,
                                                  output_map, port_map, combined_wire_map,
                                                  parent_port_chain);

                    if (source && source != dest) {
                        FFEdge edge;
                        edge.source = source;
                        edge.dest = dest;
                        edge.comb_path = assign.rhs_signals;
                        edges.push_back(edge);
                    } else if (!source) {
                        // Try resolving through continuous assigns
                        std::vector<FFNode*> resolved;
                        bool has_comb = false;
                        resolveToFFs(rhs_sig, readRanges({assign.value}, rhs_sig), inst_path, output_map,
                                     port_map, combined_wire_map, cont_assigns, resolved,
                                     has_comb, 0, parent_port_chain);
                        for (auto* src : resolved) {
                            if (src && src != dest) {
                                FFEdge edge;
                                edge.source = src;
                                edge.dest = dest;
                                edge.comb_path = assign.rhs_signals;
                                edge.has_comb_logic = has_comb;
                                edges.push_back(edge);
                            }
                        }
                    }
                }
            }
        }

        // Recurse into child instances. Append the current port_map to the
        // chain so deeper descendants can chase a port-to-port connection
        // back through this level. Pass combined_wire_map so wires from
        // any ancestor remain visible. Also push the current instance's
        // cont_assigns onto the parallel ancestor stack so descendants
        // can chase ancestor `assign d_o = d_i;` /
        // `always_comb d_o = d_i;` renames.
        if (body_member.kind == slang::ast::SymbolKind::Instance) {
            auto& child = body_member.as<slang::ast::InstanceSymbol>();
            std::string child_path = inst_path + "." + std::string(child.name);
            auto child_chain = parent_port_chain;
            child_chain.emplace_back(port_map, inst_path);
            // Round 34 CDC-3 fix (mirror of the recursion-cap added at
            // the other push site): bound g_parent_cont_chain to avoid
            // unbounded TLS growth on pathological hierarchies.
            constexpr size_t kMaxParentChain = 32;
            if (g_parent_cont_chain.size() >= kMaxParentChain) {
                static std::atomic<bool> warned{false};
                if (!warned.exchange(true)) {
                    std::cerr << "svlens cdc: warning: parent-context "
                              << "chain depth >= " << kMaxParentChain
                              << " in scope recursion; deeper ancestor "
                              << "renames will be skipped\n";
                }
            } else {
                g_parent_cont_chain.push_back(&cont_assigns);
                processInstanceEdges(child, child_path, output_map, combined_wire_map,
                                     edges, child_chain);
                g_parent_cont_chain.pop_back();
            }
        }
    }

    // Walk generate blocks at this instance level. slang elaborates a
    // `for (genvar i = 0; i < N; i++) begin : gen_x ... end` block into a
    // GenerateBlockArray containing N GenerateBlockSymbol entries; each
    // entry is itself a Scope holding its own procedural blocks and any
    // child module instances. The CDC connectivity tracker needs to walk
    // those blocks too -- otherwise per-bit synchronizers built with a
    // generate-for (the canonical cdc_fifo_gray pattern) are invisible.
    processGenerateBlocks(inst.body, inst, inst_path, output_map,
                          combined_wire_map, edges, parent_port_chain,
                          port_map, cont_assigns);
}

void ConnectivityBuilder::findFFtoFFEdges(
    const std::unordered_map<std::string, FFNode*>& output_map)
{
    std::unordered_map<std::string, FFNode*> empty_wire_map;

    // Instance facts and resolutions for resolveThroughHierarchy, shared by
    // the whole walk.
    InstanceFactsCache instance_facts;
    WalkMemo walk_memo;
    g_instance_facts = &instance_facts;
    g_walk_memo = &walk_memo;
    struct ResetFacts {
        ~ResetFacts() {
            g_instance_facts = nullptr;
            g_walk_memo = nullptr;
        }
    } reset_facts;

    // The elaborated tops only, as in FFClassifier::analyze().
    for (const auto* inst : compilation_.getRoot().topInstances) {
        if (!inst) continue;
        processInstanceEdges(*inst, std::string(inst->name), output_map, empty_wire_map, edges_);
    }
}

void ConnectivityBuilder::analyze() {
    auto output_map = buildFFOutputMap();
    findFFtoFFEdges(output_map);
}

const std::vector<FFEdge>& ConnectivityBuilder::getEdges() const {
    return edges_;
}

} // namespace sv_cdccheck
