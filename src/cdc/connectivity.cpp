#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/ast_utils.h"
#include "ContinuousAssignment.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <iostream>
#include <unordered_set>

namespace sv_cdccheck {

namespace {
// RHS signals of one continuous driver. `pure` marks a driver that only
// routes bits (rename, select, concatenation): it adds no glitch-prone logic.
struct ContDriver {
    std::vector<std::string> signals;
    bool pure = false;
};
struct ContAssignMap {
    std::string instance_path;
    std::unordered_map<std::string, ContDriver> drivers;
};
using PortMap = std::unordered_map<std::string, std::string>;
using PortChain = std::vector<std::pair<PortMap, std::string>>;

// FF sources behind an input port whose connection is not a plain FF name
// (`.d(a & b)`, `.d(w)` with `assign w = ...`), resolved in the parent scope.
// Keyed by "<child instance path>.<port>".
struct PortExprSources {
    std::vector<FFNode*> ffs;
    bool comb = false;  // resolved through a continuous driver or expression
    bool logic = false; // that driver or expression contains gates or muxes
    // For a concatenation port expression (`.d({a1 & a2, c1 & c2})`): the
    // operand each source FF feeds. Sources in different operands drive
    // different bits and are never merged by logic.
    std::unordered_map<const FFNode*, int> operand_of;
};
thread_local std::unordered_map<std::string, PortExprSources> g_port_expr_sources;
// While building one edge set: source FF -> "<port>#<operand>" bit group,
// filled by resolveToFFs when it resolves through a concatenation port.
thread_local std::unordered_map<const FFNode*, std::string>* g_merge_groups = nullptr;

// Look up `path` in the FF output map; a struct member path that is not an FF
// itself falls back to the enclosing struct register (`cfg_q.val` -> `cfg_q`).
// `member_dots` bounds how many trailing components may be member names.
FFNode* lookupFF(const std::unordered_map<std::string, FFNode*>& output_map, std::string path, size_t member_dots) {
    while (true) {
        if (auto it = output_map.find(path); it != output_map.end())
            return it->second;
        if (member_dots == 0)
            return nullptr;
        auto dot = path.rfind('.');
        if (dot == std::string::npos)
            return nullptr;
        path.resize(dot);
        --member_dots;
    }
}

// `wire_map` lookup that, like lookupFF, lets a struct member of a wire driven
// by a child output port (`r.en` where `r` <- `u_regs.reg2hw`) resolve to the
// whole register. Wire keys are scope-local, so every dot is a member access.
FFNode* lookupWire(const std::unordered_map<std::string, FFNode*>& wire_map, std::string name) {
    while (true) {
        if (auto it = wire_map.find(name); it != wire_map.end())
            return it->second;
        auto dot = name.rfind('.');
        if (dot == std::string::npos)
            return nullptr;
        name.resize(dot);
    }
}

size_t memberDots(const std::string& name) {
    return static_cast<size_t>(std::count(name.begin(), name.end(), '.'));
}

// Map a name through a port map. A member access `port.field` maps through
// its head so packed-struct fields follow the port connection.
bool mapThroughPort(const PortMap& port_map, std::string& name) {
    if (auto it = port_map.find(name); it != port_map.end()) {
        name = it->second;
        return true;
    }
    auto dot = name.find('.');
    if (dot == std::string::npos)
        return false;
    if (auto it = port_map.find(name.substr(0, dot)); it != port_map.end()) {
        name = it->second + name.substr(dot);
        return true;
    }
    return false;
}
} // namespace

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
        if (current->kind == EK::MemberAccess)
            return memberReferenceName(*current);
        return "";
    }
}

// Module ports and nets use instance-relative names in the port and wire maps.
// A declaration inside a generate block instead needs its elaborated path:
// different loop entries (and the enclosing module) may reuse its leaf name.
static std::string generateScopedName(const slang::ast::Scope& scope, const std::string& name) {
    using SK = slang::ast::SymbolKind;
    const auto head = std::string_view(name).substr(0, name.find('.'));
    for (auto* current = &scope; current; current = current->asSymbol().getParentScope()) {
        const auto kind = current->asSymbol().kind;
        if (kind != SK::GenerateBlock && kind != SK::GenerateBlockArray)
            break;
        const auto* symbol = current->find(head);
        if (symbol && (symbol->kind == SK::Net || symbol->kind == SK::Variable))
            return symbol->getHierarchicalPath() + name.substr(head.size());
    }
    return name;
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
            port_map[std::string(conn->port.name)] = generateScopedName(*inst.getParentScope(), actual);
        }
    }
    return port_map;
}

// Extract the wire an output port connection drives. slang models output
// connections as assignments (wire = port_internal); the wire may be a struct
// member such as `reg2hw.ctrl.q`.
static std::string extractWireNameFromExpr(const slang::ast::Expression& expr) {
    if (expr.kind == slang::ast::ExpressionKind::NamedValue)
        return std::string(expr.as<slang::ast::NamedValueExpression>().symbol.name);
    if (expr.kind == slang::ast::ExpressionKind::Assignment)
        return memberReferenceName(expr.as<slang::ast::AssignmentExpression>().left());
    return "";
}

// Chase continuous drivers of an output port inside a child instance,
// including drivers that live in generate blocks and drivers of individual
// struct members (`assign reg2hw.en = en_q;`). Each driver that names an FF
// maps `<parent wire><member suffix>` to that FF.
static void chaseOutputPortDrivers(const slang::ast::Scope& scope, const std::string& scope_path,
                                   const std::string& child_path, const std::string& port_name,
                                   const std::string& wire_name,
                                   const std::unordered_map<std::string, FFNode*>& output_map,
                                   std::unordered_map<std::string, FFNode*>& wire_map,
                                   svlens::ContinuousAssignmentCache& continuousAssignments, int depth = 0) {
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated)
                continue;
            const std::string gen_name = gen.getExternalName();
            chaseOutputPortDrivers(gen, gen_name.empty() ? scope_path : scope_path + "." + gen_name, child_path,
                                   port_name, wire_name, output_map, wire_map, continuousAssignments, depth);
            continue;
        }
        if (member.kind == slang::ast::SymbolKind::Instance && depth < 8) {
            // A grandchild output drives the port or one of its members
            // (`subreg u_en(.q(reg2hw.en.q))`, the OpenTitan reg_top shape).
            const auto& grandchild = member.as<slang::ast::InstanceSymbol>();
            const std::string grandchild_path = scope_path + "." + std::string(grandchild.name);
            for (const auto* conn : grandchild.getPortConnections()) {
                if (!conn || conn->port.kind != slang::ast::SymbolKind::Port ||
                    conn->port.as<slang::ast::PortSymbol>().direction != slang::ast::ArgumentDirection::Out)
                    continue;
                const auto* expr = conn->getExpression();
                const std::string driven = expr ? extractWireNameFromExpr(*expr) : std::string();
                if (driven != port_name && !driven.starts_with(port_name + "."))
                    continue;
                const std::string target = wire_name + driven.substr(port_name.size());
                const std::string inner_port(conn->port.name);
                if (auto it = output_map.find(grandchild_path + "." + inner_port); it != output_map.end())
                    wire_map.emplace(target, it->second);
                else
                    chaseOutputPortDrivers(grandchild.body, grandchild_path, grandchild_path, inner_port, target,
                                           output_map, wire_map, continuousAssignments, depth + 1);
            }
            continue;
        }
        const auto* continuous = continuousAssignments(member);
        if (!continuous)
            continue;
        const std::string lhs_name = memberReferenceName(continuous->left());
        std::string suffix;
        if (lhs_name == port_name)
            suffix.clear();
        else if (lhs_name.starts_with(port_name + "."))
            suffix = lhs_name.substr(port_name.size());
        else
            continue;
        // RHS should name the source FF (optionally through a select).
        if (!isPureWiring(continuous->right()))
            continue;
        std::string rhs_name = extractExprSignalName(continuous->right());
        if (rhs_name.empty())
            continue;
        FFNode* src = lookupFF(output_map, scope_path + "." + rhs_name, memberDots(rhs_name));
        if (!src && scope_path != child_path)
            src = lookupFF(output_map, child_path + "." + rhs_name, memberDots(rhs_name));
        if (src)
            wire_map.emplace(wire_name + suffix, src);
    }
}

// Build a map: wire/signal name -> FFNode* for output ports of child instances
// E.g., if child u_a has output q connected to wire_ab, map wire_ab -> u_a.q FF
static void buildWireToFFMap(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    std::unordered_map<std::string, FFNode*>& wire_map)
{
    // The per-port scan below revisits every child member; build each net
    // declaration assignment once instead of once per output port.
    svlens::ContinuousAssignmentCache continuousAssignments;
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
            // assign inside the child: `assign port_name = local_ff;`, or
            // per member for a struct port. Chase one level of cont-assign
            // indirection so the wire still resolves back to the FF.
            chaseOutputPortDrivers(child.body, child_path, child_path, std::string(conn->port.name), wire_name,
                                   output_map, wire_map, continuousAssignments);
        }
    }
}

// Stack of ancestor cont_assigns maps, parallel to parent_port_chain.
// Maintained by processInstanceEdges via push/pop around the recursive
// descent so findFFByName can chase `assign d_o = d_i;` /
// `always_comb d_o = d_i;` renames at any ancestor level. File-scope
// rather than threaded through every function signature because the
// chain is conceptually 1:1 with parent_port_chain and refactoring
// every helper signature would hurt readability for a localized
// detail.
namespace {
thread_local std::vector<const ContAssignMap*> g_parent_cont_chain;
}

// Find an FFNode by signal name within a given instance scope.
// Uses port_map to resolve port names to actual parent signals,
// and wire_map to resolve parent wires to FF outputs.
// `parent_port_chain` is a stack of (port_map, parent_path) for ancestors
// that lets the resolver walk port chains across multiple submodule
// boundaries when a port maps to another port (Finding 2 fix).
static FFNode* findFFByName(const std::string& sig_name, const std::string& inst_path,
                            const std::unordered_map<std::string, FFNode*>& output_map, const PortMap& port_map,
                            const std::unordered_map<std::string, FFNode*>& wire_map,
                            const PortChain& parent_port_chain = {}) {
    // Try full scoped path first (same instance)
    std::string full_name = inst_path + "." + sig_name;
    auto it = output_map.find(full_name);
    if (it != output_map.end())
        return it->second;
    // A member of a local struct register (`cfg_q.val` -> `cfg_q`). A member
    // of a port is resolved through the port connection below.
    if (sig_name.find('.') != std::string::npos && !port_map.contains(sig_name.substr(0, sig_name.find('.')))) {
        if (auto* ff = lookupFF(output_map, full_name, memberDots(sig_name)))
            return ff;
    }

    // Try just the signal name as a full path
    if (auto* ff = lookupFF(output_map, sig_name, memberDots(sig_name)))
        return ff;

    // Resolve through port connection: sig_name is a port, trace to actual signal.
    // Walk up the parent_port_chain so that a port wired to another port at
    // the next level is also resolved (multi-level submodule traversal).
    std::string current = sig_name;
    const bool is_port = mapThroughPort(port_map, current);
    if (!is_port) {
        // Only a non-port signal may use a local/ancestor wire map by its
        // unqualified name. An input port with the same spelling can be
        // connected to a different parent net.
        auto wit = wire_map.find(sig_name);
        if (wit != wire_map.end())
            return wit->second;
    }
    if (is_port) {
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
        if (auto* ff = lookupWire(wire_map, current))
            return ff;

        std::string parent_path;
        auto last_dot = inst_path.rfind('.');
        if (last_dot != std::string::npos) {
            parent_path = inst_path.substr(0, last_dot);
            if (auto* ff = lookupFF(output_map, parent_path + "." + current, memberDots(current)))
                return ff;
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
            // continue the resolution from there.
            if (cidx > 0) {
                --cidx;
                const auto& ancestor_cont = g_parent_cont_chain[cidx]->drivers;
                auto cit = ancestor_cont.find(current);
                if (cit != ancestor_cont.end() && cit->second.signals.size() == 1) {
                    current = cit->second.signals.front();
                }
            }
            if (!mapThroughPort(ancestor_port_map, current))
                break;
            if (auto* ff = lookupWire(wire_map, current))
                return ff;
            std::string anc_parent;
            auto adot = ancestor_path.rfind('.');
            if (adot != std::string::npos) {
                anc_parent = ancestor_path.substr(0, adot);
                if (auto* ff = lookupFF(output_map, anc_parent + "." + current, memberDots(current)))
                    return ff;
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
        if (auto* ff = lookupFF(output_map, ancestor + "." + current, memberDots(current)))
            return ff;
    }

    return nullptr;
}

// Collect one map for the instance, including all elaborated generate scopes.
// Index a generated driver by the declaration it drives, which can be outside
// the block containing the assignment.
static void collectScopeContinuousAssigns(const slang::ast::Scope& scope, ContAssignMap& cont_assigns) {
    auto record = [&](const std::string& lhs, std::vector<std::string> signals, bool pure, bool continuous) {
        const auto key = generateScopedName(scope, lhs);
        for (auto& signal : signals)
            signal = generateScopedName(scope, signal);
        ContDriver driver{std::move(signals), pure};
        if (continuous)
            cont_assigns.drivers.insert_or_assign(key, std::move(driver));
        else
            cont_assigns.drivers.emplace(key, std::move(driver));
    };
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (!gen.isUninstantiated)
                collectScopeContinuousAssigns(gen, cont_assigns);
            continue;
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            for (auto* entry : member.as<slang::ast::GenerateBlockArraySymbol>().entries)
                if (entry && !entry->isUninstantiated)
                    collectScopeContinuousAssigns(*entry, cont_assigns);
            continue;
        }
        // `assign w = expr;` and `wire w = expr;` both drive w continuously.
        if (const auto* continuous = svlens::continuousAssignment(member)) {
            auto& assign_expr = *continuous;
            std::string lhs_name = memberReferenceName(assign_expr.left());
            if (lhs_name.empty()) continue;

            std::vector<std::string> signals;
            collectReferencedSignals(assign_expr.right(), signals);
            record(lhs_name, std::move(signals), isPureWiring(assign_expr.right()), true);
            continue;
        }

        // always_comb / always_latch blocks with single-statement
        // assignments behave like continuous assigns for connectivity
        // purposes. Treat `always_comb wire = source;` (or
        // `always_comb begin wire = source; end`) the same as
        // `assign wire = source;` so propagation through the OpenTitan
        // prim_flop_2sync `always_comb d_o = d_i;` pattern works.
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysComb &&
                block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysLatch)
                continue;
            std::vector<AssignInfo> infos;
            collectAssignments(block.getBody(), infos, &block);
            for (auto& info : infos) {
                if (info.lhs_name.empty()) continue;
                record(info.lhs_name, std::move(info.rhs_signals), false, false);
            }
        }
    }
}

// Resolve a signal name through continuous assigns to find underlying FF sources.
// Returns all FF sources reachable through combinational logic.
// Sets has_comb to true if resolution went through a logic (non-wiring)
// continuous driver or a port connected to a logic expression.
static void resolveToFFs(const std::string& sig_name, const std::string& inst_path,
                         const std::unordered_map<std::string, FFNode*>& output_map, const PortMap& port_map,
                         const std::unordered_map<std::string, FFNode*>& wire_map, const ContAssignMap& cont_assigns,
                         std::vector<FFNode*>& result, bool& has_comb, int depth = 0,
                         const PortChain& parent_port_chain = {}, bool* has_logic = nullptr,
                         std::unordered_set<std::string>* visited = nullptr) {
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
    // Shared comb cones would otherwise be re-walked once per path.
    std::unordered_set<std::string> local_visited;
    if (!visited)
        visited = &local_visited;
    if (!visited->insert(sig_name).second)
        return;

    auto add = [&result](FFNode* ff) {
        if (std::find(result.begin(), result.end(), ff) == result.end())
            result.push_back(ff);
    };

    // Try direct FF lookup first
    FFNode* ff = findFFByName(sig_name, inst_path, output_map, port_map, wire_map,
                              parent_port_chain);
    if (ff) {
        add(ff);
        return;
    }

    // A port whose connection is an expression (or a comb-driven parent
    // net) was resolved in the parent scope; walk up port-to-port renames.
    {
        std::string current = sig_name;
        std::string level_path = inst_path;
        const PortMap* level_ports = &port_map;
        auto chain_it = parent_port_chain.rbegin();
        auto record = [&](const std::string& key) {
            auto pe = g_port_expr_sources.find(key);
            if (pe == g_port_expr_sources.end())
                return false;
            for (auto* src : pe->second.ffs) {
                add(src);
                if (auto op = pe->second.operand_of.find(src); g_merge_groups && op != pe->second.operand_of.end())
                    g_merge_groups->emplace(src, key + "#" + std::to_string(op->second));
            }
            has_comb = has_comb || pe->second.comb;
            if (has_logic && pe->second.logic)
                *has_logic = true;
            return true;
        };
        // An FF inside a generate scope of the child reads the port by its
        // bare name; try the enclosing scopes up to the instance itself.
        const std::string stop = parent_port_chain.empty() ? std::string{} : parent_port_chain.back().second;
        for (std::string scope = inst_path; !scope.empty() && scope != stop;) {
            if (record(scope + "." + current))
                return;
            auto dot = scope.rfind('.');
            if (dot == std::string::npos)
                break;
            scope.resize(dot);
        }
        while (true) {
            if (level_path != inst_path && record(level_path + "." + current))
                return;
            if (!level_ports || !mapThroughPort(*level_ports, current) || chain_it == parent_port_chain.rend())
                break;
            level_ports = &chain_it->first;
            level_path = chain_it->second;
            ++chain_it;
        }
    }

    // Try resolving through continuous assigns
    auto it = cont_assigns.drivers.find(sig_name);
    if (it != cont_assigns.drivers.end()) {
        has_comb = true;
        if (has_logic && !it->second.pure)
            *has_logic = true;
        // Generated locals already carry their declaration path. The other
        // operands belong to the module, regardless of where the consumer is.
        for (auto& rhs : it->second.signals) {
            resolveToFFs(rhs, cont_assigns.instance_path, output_map, port_map, wire_map, cont_assigns, result,
                         has_comb, depth + 1, parent_port_chain, has_logic, visited);
        }
    }
}

// Resolve every input port of `child` whose connection is not a plain FF
// name in the parent scope, so the child can see through `.d(a & b)` and
// `.d(w)` where `w` is a continuously driven parent net.
static void recordPortExprSources(const slang::ast::InstanceSymbol& child, const std::string& child_path,
                                  const std::string& parent_path,
                                  const std::unordered_map<std::string, FFNode*>& output_map,
                                  const PortMap& parent_port_map,
                                  const std::unordered_map<std::string, FFNode*>& wire_map,
                                  const ContAssignMap& cont_assigns, const PortChain& parent_port_chain) {
    for (auto* conn : child.getPortConnections()) {
        if (!conn || conn->port.kind != slang::ast::SymbolKind::Port)
            continue;
        if (conn->port.as<slang::ast::PortSymbol>().direction != slang::ast::ArgumentDirection::In)
            continue;
        auto* expr = conn->getExpression();
        if (!expr)
            continue;
        const bool pure = isPureWiring(*expr);
        if (pure) {
            // A plain name that already resolves to an FF is handled by the
            // ordinary port-map walk.
            const std::string actual = generateScopedName(*child.getParentScope(), extractExprSignalName(*expr));
            if (actual.empty() ||
                findFFByName(actual, parent_path, output_map, parent_port_map, wire_map, parent_port_chain))
                continue;
        }
        std::vector<std::string> refs;
        collectReferencedSignals(*expr, refs);
        if (refs.empty())
            continue;
        PortExprSources sources;
        bool has_comb = !pure;
        bool has_logic = !pure;
        for (const auto& ref : refs) {
            resolveToFFs(generateScopedName(*child.getParentScope(), ref), parent_path, output_map, parent_port_map,
                         wire_map, cont_assigns, sources.ffs, has_comb, 0, parent_port_chain, &has_logic);
        }
        if (sources.ffs.empty())
            continue;
        const auto* bare = expr;
        while (bare->kind == slang::ast::ExpressionKind::Conversion)
            bare = &bare->as<slang::ast::ConversionExpression>().operand();
        if (bare->kind == slang::ast::ExpressionKind::Concatenation) {
            int index = 0;
            for (const auto* operand : bare->as<slang::ast::ConcatenationExpression>().operands()) {
                std::vector<std::string> operand_refs;
                if (operand)
                    collectReferencedSignals(*operand, operand_refs);
                std::vector<FFNode*> operand_ffs;
                bool ignored_comb = false;
                for (const auto& ref : operand_refs)
                    resolveToFFs(generateScopedName(*child.getParentScope(), ref), parent_path, output_map,
                                 parent_port_map, wire_map, cont_assigns, operand_ffs, ignored_comb, 0,
                                 parent_port_chain);
                for (const auto* ff : operand_ffs) {
                    auto [it, inserted] = sources.operand_of.emplace(ff, index);
                    if (!inserted && it->second != index)
                        it->second = -1; // feeds several bits: no single group
                }
                ++index;
            }
            std::erase_if(sources.operand_of, [](const auto& entry) { return entry.second < 0; });
        }
        sources.comb = has_comb || !pure || extractExprSignalName(*expr).empty();
        sources.logic = has_logic;
        g_port_expr_sources[child_path + "." + std::string(conn->port.name)] = std::move(sources);
    }
}

namespace {
// Per-target logic of the always_comb / always_latch blocks of one scope:
// every value assigned to the target and every condition or case selector
// on the way to those assignments.
struct CombLogic {
    std::vector<GuardExpr> values;
    std::vector<GuardExpr> controls;
};

// Flop-output wires and continuous drivers of one instance body, built once
// per instance for capture-condition logic.
struct ScopeDrivers {
    std::unordered_map<std::string, FFNode*> wire_map;
    // `assign w = expr;` / `wire w = expr;` -> expr.
    std::unordered_map<std::string, GuardExpr> cont_logic;
    std::unordered_map<std::string, CombLogic> comb_logic;
    // Targets of blocks with statements or assignment shapes this walk does
    // not model.
    std::unordered_set<std::string> opaque_comb;
};
thread_local std::unordered_map<std::string, ScopeDrivers> g_scope_drivers;
thread_local std::unordered_map<std::string, std::vector<FFNode*>> g_ffs_by_module;

// ScopeDrivers is indexed by instance-local names. A procedural local
// shadowing a module signal cannot be used as that signal's driver.
bool isModuleSignal(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    return expr.kind == ExpressionKind::NamedValue &&
           expr.as<NamedValueExpression>().symbol.getParentScope()->asSymbol().kind == SymbolKind::InstanceBody;
}

GuardExpr functionCopy(const slang::ast::CallExpression& call) {
    using namespace slang::ast;
    if (call.isSystemCall() || call.thisClass() || call.arguments().size() != 1 ||
        !isModuleSignal(*call.arguments()[0]))
        return {};
    const auto& sub = *std::get<const SubroutineSymbol*>(call.subroutine);
    const auto args = sub.getArguments();
    const auto& body = sub.getBody();
    if (args.size() != 1 || args[0]->direction != ArgumentDirection::In || body.kind != StatementKind::Return)
        return {};
    const auto* result = body.as<ReturnStatement>().expr;
    if (!result || result->kind != ExpressionKind::NamedValue || result->getSymbolReference() != args[0])
        return {};
    return buildGuardExpr(*call.arguments()[0]);
}

// A task contributes a driver only if its whole body copies an input formal
// to an output formal. Slang represents the output actual as an lvalue assignment.
const slang::ast::Expression* taskCopy(const slang::ast::CallExpression& call, std::string& target) {
    using namespace slang::ast;
    if (call.isSystemCall() || call.thisClass() || call.getSubroutineKind() != SubroutineKind::Task ||
        call.arguments().size() != 2)
        return nullptr;
    const auto& task = *std::get<const SubroutineSymbol*>(call.subroutine);
    const auto args = task.getArguments();
    if (args.size() != 2 || task.getBody().kind != StatementKind::ExpressionStatement)
        return nullptr;
    const auto& expr = task.getBody().as<ExpressionStatement>().expr;
    if (expr.kind != ExpressionKind::Assignment)
        return nullptr;
    const auto& copy = expr.as<AssignmentExpression>();
    const unsigned out = args[0]->direction == ArgumentDirection::Out ? 0 : 1;
    const unsigned in = 1 - out;
    if (args[out]->direction != ArgumentDirection::Out || args[in]->direction != ArgumentDirection::In ||
        copy.isCompound() || copy.isNonBlocking() || copy.timingControl ||
        copy.left().kind != ExpressionKind::NamedValue || copy.right().kind != ExpressionKind::NamedValue ||
        copy.left().getSymbolReference() != args[out] || copy.right().getSymbolReference() != args[in])
        return nullptr;
    const auto& actual = *call.arguments()[out];
    if (actual.kind != ExpressionKind::Assignment || !actual.as<AssignmentExpression>().isLValueArg())
        return nullptr;
    const auto& lhs = actual.as<AssignmentExpression>().left();
    if (!isModuleSignal(lhs) || !isModuleSignal(*call.arguments()[in]))
        return nullptr;
    target = memberReferenceName(lhs);
    return call.arguments()[in];
}

// For an unconditional copy independent of the loop index, visiting once
// suffices if the loop executes at least once. An empty or runtime-sized
// loop might leave the old enable latched.
const slang::ast::Statement* loopCopyBody(const slang::ast::Statement& stmt, const slang::ast::Symbol& owner) {
    using namespace slang::ast;
    const Statement* body;
    if (stmt.kind == StatementKind::ForLoop) {
        const auto& loop = stmt.as<ForLoopStatement>();
        if (loop.loopVars.size() != 1 || !loop.stopExpr || loop.steps.size() != 1 ||
            loop.steps[0]->kind != ExpressionKind::UnaryOp)
            return nullptr;
        const auto* var = loop.loopVars.front();
        if (loop.stopExpr->kind != ExpressionKind::BinaryOp)
            return nullptr;
        const auto& cond = loop.stopExpr->as<BinaryExpression>();
        if (!OpInfo::isComparison(cond.op) || cond.left().kind != ExpressionKind::NamedValue ||
            cond.left().getSymbolReference() != var)
            return nullptr;
        const auto& step = loop.steps[0]->as<UnaryExpression>();
        if (!OpInfo::isLValue(step.op) || step.operand().kind != ExpressionKind::NamedValue ||
            step.operand().getSymbolReference() != var || !var->getInitializer())
            return nullptr;
        EvalContext context(*var);
        if (!cond.right().eval(context).isInteger())
            return nullptr;
        context.pushEmptyFrame();
        const auto initial = var->getInitializer()->eval(context);
        if (!initial.isInteger())
            return nullptr;
        context.createLocal(var, initial);
        if (!loop.stopExpr->eval(context).isTrue())
            return nullptr;
        body = &loop.body;
    } else if (stmt.kind == StatementKind::RepeatLoop) {
        const auto& loop = stmt.as<RepeatLoopStatement>();
        EvalContext context(owner);
        const auto count = loop.count.eval(context);
        if (!count.isInteger() || count.integer().as<int64_t>().value_or(0) <= 0)
            return nullptr;
        body = &loop.body;
    } else {
        const auto& loop = stmt.as<ForeachLoopStatement>();
        if (loop.arrayRef.kind != ExpressionKind::NamedValue ||
            !std::all_of(loop.loopDims.begin(), loop.loopDims.end(),
                         [](const auto& dim) { return dim.range.has_value(); }))
            return nullptr;
        body = &loop.body;
    }
    if (body->kind == StatementKind::Block && body->as<BlockStatement>().blockKind == StatementBlockKind::Sequential)
        body = &body->as<BlockStatement>().body;
    if (body->kind != StatementKind::ExpressionStatement)
        return nullptr;
    const auto& expr = body->as<ExpressionStatement>().expr;
    if (expr.kind != ExpressionKind::Assignment)
        return nullptr;
    const auto& assign = expr.as<AssignmentExpression>();
    if (assign.isCompound() || !assign.isBlocking() || assign.timingControl || !isModuleSignal(assign.left()) ||
        !isModuleSignal(assign.right()))
        return nullptr;
    return body;
}

void collectCombLogic(const slang::ast::Statement& stmt, const slang::ast::Symbol& owner,
                      const std::vector<GuardExpr>& controls, std::unordered_map<std::string, CombLogic>& logic,
                      std::vector<std::string>& targets, std::unordered_set<std::string>& opaque_targets,
                      bool& opaque) {
    using SK = slang::ast::StatementKind;
    switch (stmt.kind) {
    case SK::Empty:
    case SK::VariableDeclaration:
        break;
    case SK::ExpressionStatement: {
        const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
        if (expr.kind == slang::ast::ExpressionKind::Call && controls.empty()) {
            std::string lhs;
            if (const auto* rhs = taskCopy(expr.as<slang::ast::CallExpression>(), lhs)) {
                logic[lhs].values.push_back(buildGuardExpr(*rhs));
                targets.push_back(std::move(lhs));
                break;
            }
        }
        if (expr.kind != slang::ast::ExpressionKind::Assignment) {
            opaque = true;
            break;
        }
        const auto& assign = expr.as<slang::ast::AssignmentExpression>();
        std::string lhs = memberReferenceName(assign.left());
        if (lhs.empty() || assign.isCompound()) {
            // Partial or packed-concatenation targets: values per target
            // are not separable here.
            splitAssignmentByLHS(assign, [&](std::string target, std::vector<std::string>) {
                opaque_targets.insert(target);
                targets.push_back(std::move(target));
            });
            break;
        }
        auto& into = logic[lhs];
        if (assign.right().kind == slang::ast::ExpressionKind::Call && controls.empty() &&
            isModuleSignal(assign.left()) && assign.isBlocking() && !assign.timingControl)
            into.values.push_back(functionCopy(assign.right().as<slang::ast::CallExpression>()));
        else
            into.values.push_back(buildGuardExpr(assign.right()));
        into.controls.insert(into.controls.end(), controls.begin(), controls.end());
        targets.push_back(std::move(lhs));
        break;
    }
    case SK::ForLoop:
    case SK::RepeatLoop:
    case SK::ForeachLoop:
        if (const auto* body = loopCopyBody(stmt, owner); body && controls.empty())
            collectCombLogic(*body, owner, controls, logic, targets, opaque_targets, opaque);
        else
            opaque = true;
        break;
    case SK::Timed:
        collectCombLogic(stmt.as<slang::ast::TimedStatement>().stmt, owner, controls, logic, targets, opaque_targets,
                         opaque);
        break;
    case SK::Block:
        collectCombLogic(stmt.as<slang::ast::BlockStatement>().body, owner, controls, logic, targets, opaque_targets,
                         opaque);
        break;
    case SK::List:
        for (const auto* child : stmt.as<slang::ast::StatementList>().list)
            if (child)
                collectCombLogic(*child, owner, controls, logic, targets, opaque_targets, opaque);
        break;
    case SK::Conditional: {
        const auto& cond = stmt.as<slang::ast::ConditionalStatement>();
        auto inner = controls;
        for (const auto& condition : cond.conditions)
            inner.push_back(buildGuardExpr(*condition.expr));
        collectCombLogic(cond.ifTrue, owner, inner, logic, targets, opaque_targets, opaque);
        if (cond.ifFalse)
            collectCombLogic(*cond.ifFalse, owner, inner, logic, targets, opaque_targets, opaque);
        break;
    }
    case SK::Case: {
        const auto& cs = stmt.as<slang::ast::CaseStatement>();
        auto inner = controls;
        inner.push_back(buildGuardExpr(cs.expr));
        for (const auto& item : cs.items)
            for (const auto* e : item.expressions)
                if (e)
                    inner.push_back(buildGuardExpr(*e));
        for (const auto& item : cs.items)
            if (item.stmt)
                collectCombLogic(*item.stmt, owner, inner, logic, targets, opaque_targets, opaque);
        if (cs.defaultCase)
            collectCombLogic(*cs.defaultCase, owner, inner, logic, targets, opaque_targets, opaque);
        break;
    }
    default:
        opaque = true;
        break;
    }
}

void collectScopeDriverLogic(const slang::ast::Scope& scope, ScopeDrivers& drivers, bool top) {
    for (const auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            const auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (!gen.isUninstantiated)
                collectScopeDriverLogic(gen, drivers, false);
            continue;
        }
        // For capture conditions the instance body's driver takes precedence.
        if (const auto* continuous = svlens::continuousAssignment(member)) {
            std::string lhs = memberReferenceName(continuous->left());
            if (lhs.empty())
                continue;
            if (top)
                drivers.cont_logic.insert_or_assign(lhs, buildGuardExpr(continuous->right()));
            else
                drivers.cont_logic.emplace(lhs, buildGuardExpr(continuous->right()));
            continue;
        }
        if (member.kind != slang::ast::SymbolKind::ProceduralBlock)
            continue;
        const auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
        if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysComb &&
            block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysLatch)
            continue;
        std::vector<std::string> targets;
        bool opaque = false;
        collectCombLogic(block.getBody(), block, {}, drivers.comb_logic, targets, drivers.opaque_comb, opaque);
        if (opaque)
            drivers.opaque_comb.insert(targets.begin(), targets.end());
    }
}

const ScopeDrivers& scopeDrivers(const slang::ast::InstanceSymbol& inst, const std::string& inst_path,
                                 const std::unordered_map<std::string, FFNode*>& output_map) {
    auto [it, inserted] = g_scope_drivers.try_emplace(inst_path);
    if (inserted) {
        buildWireToFFMap(inst, inst_path, output_map, it->second.wire_map);
        collectScopeDriverLogic(inst.body, it->second, true);
    }
    return it->second;
}

GuardExpr opaqueGuard() {
    return GuardExpr{};
}

GuardExpr resolveConditionLogic(const slang::ast::InstanceSymbol& inst, const std::string& inst_path,
                                const std::string& name, const std::unordered_map<std::string, FFNode*>& output_map,
                                const ScopeDrivers& drivers, std::unordered_set<std::string>& active, int depth);

// `expr` with every Signal leaf replaced by its resolved logic.
GuardExpr resolveGuardLeaves(const GuardExpr& expr, const slang::ast::InstanceSymbol& inst,
                             const std::string& inst_path, const std::unordered_map<std::string, FFNode*>& output_map,
                             const ScopeDrivers& drivers, std::unordered_set<std::string>& active, int depth) {
    // The verifier resolves absolute references in its design-wide FF map.
    if (expr.hierarchical)
        return expr;
    if (expr.op == GuardExpr::Op::Signal)
        return resolveConditionLogic(inst, inst_path, expr.name, output_map, drivers, active, depth);
    GuardExpr out;
    out.op = expr.op;
    for (const auto& arg : expr.args)
        out.args.push_back(resolveGuardLeaves(arg, inst, inst_path, output_map, drivers, active, depth));
    for (const auto& control : expr.controls)
        out.controls.push_back(resolveGuardLeaves(control, inst, inst_path, output_map, drivers, active, depth));
    return out;
}

// The logic driving net `name` of `inst`, through continuous assigns,
// always_comb drivers and child output ports, down to flops
// (`assign pulse_o = lvl_q ^ lvl;` -> Mix(lvl_q, lvl)). Leaves that are not
// flops (an input port, an undriven net, a combinational loop) are Opaque.
GuardExpr resolveConditionLogic(const slang::ast::InstanceSymbol& inst, const std::string& inst_path,
                                const std::string& name, const std::unordered_map<std::string, FFNode*>& output_map,
                                const ScopeDrivers& drivers, std::unordered_set<std::string>& active, int depth) {
    if (depth > 8)
        return opaqueGuard();
    auto flop = [&name](const FFNode* ff) {
        GuardExpr leaf;
        leaf.op = GuardExpr::Op::Signal;
        leaf.name = name;
        leaf.ff = ff;
        return leaf;
    };
    if (auto* ff = lookupFF(output_map, inst_path + "." + name, memberDots(name)))
        return flop(ff);
    if (auto* ff = lookupWire(drivers.wire_map, name))
        return flop(ff);
    const std::string key = inst_path + "." + name;
    if (!active.insert(key).second)
        return opaqueGuard();
    struct Release {
        std::unordered_set<std::string>& set;
        const std::string& key;
        ~Release() { set.erase(key); }
    } release{active, key};
    if (auto it = drivers.comb_logic.find(name); it != drivers.comb_logic.end()) {
        if (drivers.opaque_comb.contains(name))
            return opaqueGuard();
        GuardExpr select;
        select.op = GuardExpr::Op::Select;
        for (const auto& value : it->second.values)
            select.args.push_back(resolveGuardLeaves(value, inst, inst_path, output_map, drivers, active, depth + 1));
        for (const auto& control : it->second.controls)
            select.controls.push_back(
                resolveGuardLeaves(control, inst, inst_path, output_map, drivers, active, depth + 1));
        return select;
    }
    if (auto it = drivers.cont_logic.find(name); it != drivers.cont_logic.end())
        return resolveGuardLeaves(it->second, inst, inst_path, output_map, drivers, active, depth + 1);
    for (const auto& member : inst.body.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance)
            continue;
        const auto& child = member.as<slang::ast::InstanceSymbol>();
        for (const auto* conn : child.getPortConnections()) {
            if (!conn || conn->port.kind != slang::ast::SymbolKind::Port ||
                conn->port.as<slang::ast::PortSymbol>().direction != slang::ast::ArgumentDirection::Out)
                continue;
            const auto* expr = conn->getExpression();
            if (!expr || extractWireNameFromExpr(*expr) != name)
                continue;
            const std::string child_path = inst_path + "." + std::string(child.name);
            return resolveConditionLogic(child, child_path, std::string(conn->port.name), output_map,
                                         scopeDrivers(child, child_path, output_map), active, depth + 1);
        }
    }
    return opaqueGuard();
}

// Resolve the capture conditions of the flops declared in `inst` that are
// computed nets rather than flops, so SyncVerifier can see whether a
// condition such as a pulse-synchronizer output is itself synchronized.
void recordCaptureConditionCones(const slang::ast::InstanceSymbol& inst, const std::string& inst_path,
                                 const std::unordered_map<std::string, FFNode*>& output_map) {
    auto flops = g_ffs_by_module.find(inst_path);
    if (flops == g_ffs_by_module.end())
        return;
    for (auto* ff : flops->second) {
        for (const auto& condition : ff->capture_conditions) {
            if (lookupFF(output_map, inst_path + "." + condition, memberDots(condition)))
                continue;
            std::unordered_set<std::string> active;
            auto logic = resolveConditionLogic(inst, inst_path, condition, output_map,
                                               scopeDrivers(inst, inst_path, output_map), active, 0);
            if (logic.op != GuardExpr::Op::Opaque)
                ff->capture_condition_sources.emplace(condition, std::move(logic));
        }
    }
}
} // namespace

// Recursive: process an instance and its children for FF-to-FF edges
// Forward declaration: walk a Scope (InstanceBody, GenerateBlockSymbol, ...)
// looking for procedural blocks and recursing into nested generate blocks.
// Reuses the surrounding instance's port_map / wire_map / cont_assigns since
// generate blocks share scope with their enclosing module body.
static void processScopeForEdges(const slang::ast::Scope& scope, const slang::ast::InstanceSymbol& enclosing_inst,
                                 const std::string& path_prefix,
                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                 const std::unordered_map<std::string, FFNode*>& combined_wire_map,
                                 std::vector<FFEdge>& edges, const PortChain& parent_port_chain,
                                 const PortMap& enclosing_port_map, const ContAssignMap& cont_assigns);

static void processGenerateBlocks(const slang::ast::Scope& scope, const slang::ast::InstanceSymbol& enclosing_inst,
                                  const std::string& inst_path,
                                  const std::unordered_map<std::string, FFNode*>& output_map,
                                  const std::unordered_map<std::string, FFNode*>& combined_wire_map,
                                  std::vector<FFEdge>& edges, const PortChain& parent_port_chain,
                                  const PortMap& enclosing_port_map, const ContAssignMap& cont_assigns) {
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated) continue;
            std::string gen_name = gen.getExternalName();
            std::string gen_path = inst_path;
            if (!gen_name.empty())
                gen_path = inst_path + "." + gen_name;
            processScopeForEdges(gen, enclosing_inst, gen_path, output_map, combined_wire_map, edges, parent_port_chain,
                                 enclosing_port_map, cont_assigns);
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (!entry || entry->isUninstantiated) continue;
                processScopeForEdges(*entry, enclosing_inst, entry->getHierarchicalPath(), output_map,
                                     combined_wire_map, edges, parent_port_chain, enclosing_port_map, cont_assigns);
            }
        }
    }
}

static void processInstanceEdges(const slang::ast::InstanceSymbol& inst, const std::string& inst_path,
                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                 const std::unordered_map<std::string, FFNode*>& parent_wire_map,
                                 std::vector<FFEdge>& edges, const PortChain& parent_port_chain);

static void processScopeForEdges(const slang::ast::Scope& scope, const slang::ast::InstanceSymbol& enclosing_inst,
                                 const std::string& path_prefix,
                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                 const std::unordered_map<std::string, FFNode*>& combined_wire_map,
                                 std::vector<FFEdge>& edges, const PortChain& parent_port_chain,
                                 const PortMap& enclosing_port_map, const ContAssignMap& cont_assigns) {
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
                recordPortExprSources(child, child_path, path_prefix, output_map, enclosing_port_map, combined_wire_map,
                                      cont_assigns, parent_port_chain);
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
            collectAssignments(body, assignments, &block);

            for (auto& assign : assignments) {
                FFNode* dest = findFFByName(assign.lhs_name, path_prefix,
                                            output_map, enclosing_port_map,
                                            combined_wire_map, parent_port_chain);
                if (!dest) continue;
                for (const auto& ref : assign.rhs_signals) {
                    const auto rhs_sig = generateScopedName(scope, ref);
                    FFNode* source = findFFByName(rhs_sig, path_prefix,
                                                  output_map, enclosing_port_map,
                                                  combined_wire_map,
                                                  parent_port_chain);
                    if (source && source != dest) {
                        FFEdge edge;
                        edge.source = source;
                        edge.dest = dest;
                        edge.comb_path = assign.rhs_signals;
                        edge.rhs_logic = !assign.rhs_pure;
                        edges.push_back(edge);
                    } else if (source) {
                        dest->self_feedback = true;
                    } else {
                        std::vector<FFNode*> resolved;
                        bool has_comb = false;
                        bool has_logic = false;
                        std::unordered_map<const FFNode*, std::string> merge_groups;
                        g_merge_groups = &merge_groups;
                        resolveToFFs(rhs_sig, path_prefix, output_map, enclosing_port_map, combined_wire_map,
                                     cont_assigns, resolved, has_comb, 0, parent_port_chain, &has_logic);
                        g_merge_groups = nullptr;
                        for (auto* src : resolved) {
                            if (src && src != dest) {
                                FFEdge edge;
                                edge.source = src;
                                edge.dest = dest;
                                edge.comb_path = assign.rhs_signals;
                                edge.has_comb_logic = has_comb;
                                edge.has_logic = has_logic;
                                edge.rhs_logic = !assign.rhs_pure;
                                if (auto group = merge_groups.find(src); group != merge_groups.end())
                                    edge.merge_group = group->second;
                                edges.push_back(edge);
                            } else if (src) {
                                dest->self_feedback = true;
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

static void processInstanceEdges(const slang::ast::InstanceSymbol& inst, const std::string& inst_path,
                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                 const std::unordered_map<std::string, FFNode*>& parent_wire_map,
                                 std::vector<FFEdge>& edges, const PortChain& parent_port_chain = {}) {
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
    ContAssignMap cont_assigns{inst_path, {}};
    collectScopeContinuousAssigns(inst.body, cont_assigns);
    recordCaptureConditionCones(inst, inst_path, output_map);

    for (auto& body_member : inst.body.members()) {
        if (body_member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = body_member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;

            auto& body = block.getBody();
            std::vector<AssignInfo> assignments;
            collectAssignments(body, assignments, &block);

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
                        edge.rhs_logic = !assign.rhs_pure;
                        edges.push_back(edge);
                    } else if (source) {
                        dest->self_feedback = true;
                    } else {
                        // Try resolving through continuous assigns
                        std::vector<FFNode*> resolved;
                        bool has_comb = false;
                        bool has_logic = false;
                        std::unordered_map<const FFNode*, std::string> merge_groups;
                        g_merge_groups = &merge_groups;
                        resolveToFFs(rhs_sig, inst_path, output_map, port_map, combined_wire_map, cont_assigns,
                                     resolved, has_comb, 0, parent_port_chain, &has_logic);
                        g_merge_groups = nullptr;
                        for (auto* src : resolved) {
                            if (src && src != dest) {
                                FFEdge edge;
                                edge.source = src;
                                edge.dest = dest;
                                edge.comb_path = assign.rhs_signals;
                                edge.has_comb_logic = has_comb;
                                edge.has_logic = has_logic;
                                edge.rhs_logic = !assign.rhs_pure;
                                if (auto group = merge_groups.find(src); group != merge_groups.end())
                                    edge.merge_group = group->second;
                                edges.push_back(edge);
                            } else if (src) {
                                dest->self_feedback = true;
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
                recordPortExprSources(child, child_path, inst_path, output_map, port_map, combined_wire_map,
                                      cont_assigns, parent_port_chain);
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
    auto& root = compilation_.getRoot();
    std::unordered_map<std::string, FFNode*> empty_wire_map;

    for (auto& member : root.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& inst = member.as<slang::ast::InstanceSymbol>();
        std::string inst_path(inst.name);
        processInstanceEdges(inst, inst_path, output_map, empty_wire_map, edges_);
    }
}

void ConnectivityBuilder::analyze() {
    auto output_map = buildFFOutputMap();
    g_parent_cont_chain.clear();
    g_port_expr_sources.clear();
    g_scope_drivers.clear();
    g_ffs_by_module.clear();
    for (auto& ff : ff_nodes_)
        if (!ff->capture_conditions.empty())
            g_ffs_by_module[ff->module_path].push_back(ff.get());
    findFFtoFFEdges(output_map);
    g_port_expr_sources.clear();
    g_scope_drivers.clear();
    g_ffs_by_module.clear();
}

const std::vector<FFEdge>& ConnectivityBuilder::getEdges() const {
    return edges_;
}

} // namespace sv_cdccheck
