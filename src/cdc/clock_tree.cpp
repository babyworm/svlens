#include "clock_rules.h"
#include "instance_members.h"
#include "slice_writers.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ast_utils.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/Expression.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Statement.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxPrinter.h"

#include <algorithm>
#include <array>
#include <map>
#include <cmath>
#include <concepts>
#include <cstring>
#include <deque>
#include <limits>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace sv_cdccheck {

ClockTreeAnalyzer::ClockTreeAnalyzer(slang::ast::Compilation& compilation,
                                     ClockDatabase& clock_db)
    : compilation_(compilation), clock_db_(clock_db) {}

void ClockTreeAnalyzer::loadSdc(const SdcConstraints& sdc) {
    sdc_ = sdc;
}

// Defined with the PLL / ICG detectors below.
static bool isPLLName(const std::string& name);
static bool isICGName(const std::string& name);

// ── Ac_cdc05: comb-driven clock detector ──

namespace {

// Strip implicit conversions and conditionals whose condition is an
// elaboration-time constant (`USE_B ? clk_b : clk_a` with a parameter): those
// select one clock statically, so there is no runtime mux and no glitch.
const slang::ast::Expression& runtimeDriver(const slang::ast::Expression& expr,
                                            const slang::ast::Scope** scope = nullptr) {
    using EK = slang::ast::ExpressionKind;
    const auto* current = &expr;
    for (int depth = 0; depth < 64; ++depth) {
        if (current->kind == EK::Conversion) {
            current = &current->as<slang::ast::ConversionExpression>().operand();
        } else if (const auto* call = current->as_if<slang::ast::CallExpression>()) {
            const auto name = call->getSubroutineName();
            if (const auto& returned = throughGetters(*current, scope); &returned != current) {
                current = &returned;
                continue;
            }
            if (!call->isSystemCall() || (name != "$signed" && name != "$unsigned") || call->arguments().size() != 1)
                break;
            current = call->arguments()[0];
        } else if (current->kind == EK::ConditionalOp) {
            const auto* chosen = current->as<slang::ast::ConditionalExpression>().knownSide();
            if (!chosen)
                break;
            current = chosen;
        } else {
            break;
        }
    }
    return *current;
}

// `sel ? a : b` or `c[sel]` with a runtime select (through implicit
// conversions): the clock-mux shapes that the child-instance check looks for.
// Gates and inverters inside cells (ICG wrappers, prim_clock_inv, ...) are
// left to the gated-clock handling.
bool isClockMuxExpr(const slang::ast::Expression& expr) {
    const auto& driver = runtimeDriver(expr);
    const auto* bit = driver.as_if<slang::ast::ElementSelectExpression>();
    const auto* slice = driver.as_if<slang::ast::RangeSelectExpression>();
    return driver.kind == slang::ast::ExpressionKind::ConditionalOp || (bit && !bit->selector().getConstant()) ||
           (slice && !selectedIndices(*slice, slice->value()));
}

bool isCombDriverExpr(const slang::ast::Expression& expr, const slang::ast::InstanceSymbol& inst) {
    using EK = slang::ast::ExpressionKind;
    const auto& driver = runtimeDriver(expr);
    // A direct inversion of a one-bit top input changes the sampling
    // edge. An internal operand may still hide a mux or an unsafe gate.
    if (driver.kind == EK::UnaryOp && inst.isTopLevel()) {
        const auto input = clock_detail::oneBitInversionSource(driver, inst.getHierarchicalPath());
        if (!input.empty()) {
            for (const auto& member : inst.body.members()) {
                const auto* port = member.as_if<slang::ast::PortSymbol>();
                if (port && port->direction == slang::ast::ArgumentDirection::In && port->internalSymbol &&
                    port->internalSymbol->getHierarchicalPath() == input)
                    return false;
            }
        }
    }
    if (const auto* repeat = driver.as_if<slang::ast::ReplicationExpression>())
        return isCombDriverExpr(repeat->concat(), inst);
    // A word can join the logic of one clock with other clocks.
    return isClockMuxExpr(driver) || driver.kind == EK::BinaryOp || driver.kind == EK::UnaryOp ||
           driver.kind == EK::Call || std::ranges::any_of(positionalOperands(driver), [&](const auto* part) {
               return part && isCombDriverExpr(*part, inst);
           });
}

// The receiving side of an output port connection (`.o(net)`).
const slang::ast::Expression* outputConnection(const slang::ast::PortConnection& conn) {
    const auto* expr = conn.getExpression();
    const auto* assign = expr ? expr->as_if<slang::ast::AssignmentExpression>() : nullptr;
    return assign ? &assign->left() : expr;
}

// Calls `visit` for each member of an instance, also for those in its generate blocks.
template <typename Visit> void eachMember(const slang::ast::Scope& scope, const Visit& visit) {
    for (const auto& member : instanceMembers(scope)) {
        if (const auto* block = member.as_if<slang::ast::GenerateBlockSymbol>()) {
            if (!block->isUninstantiated)
                eachMember(*block, visit);
        } else if (const auto* array = member.as_if<slang::ast::GenerateBlockArraySymbol>()) {
            for (const auto* entry : array->entries)
                if (entry && !entry->isUninstantiated)
                    eachMember(*entry, visit);
        } else {
            visit(member);
        }
    }
}

// True when `child` drives its output `port` from a combinational clock mux
// (continuous assign or net initializer), directly or through a nested
// instance output. Registered glitch-free mux cells are trusted, as are
// recognized clock gates and PLLs, which have their own clock modelling.
bool childDrivesPortCombinationally(const slang::ast::InstanceSymbol& child, const slang::ast::PortSymbol& port,
                                    const std::unordered_set<std::string>& safe_mux_cells) {
    // No depth cap: the walk follows the elaborated instance tree,
    // whose depth slang already bounds, and returning false past an
    // arbitrary depth silently missed a clock mux nested deeper.
    const std::string def_name(child.getDefinition().name);
    if (safe_mux_cells.count(def_name) || isICGName(def_name) || isPLLName(def_name))
        return false;
    const slang::ast::Symbol* internal = port.internalSymbol;
    if (!internal)
        return false;
    for (const auto& member : instanceMembers(child.body)) {
        if (member.kind == slang::ast::SymbolKind::ContinuousAssign) {
            const auto& assignRaw = member.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
            if (assignRaw.kind != slang::ast::ExpressionKind::Assignment)
                continue;
            const auto& assign = assignRaw.as<slang::ast::AssignmentExpression>();
            if (namedSignal(assign.left()) == internal && isClockMuxExpr(assign.right()))
                return true;
        } else if (member.kind == slang::ast::SymbolKind::Net && &member == internal) {
            const auto* init = member.as<slang::ast::NetSymbol>().getInitializer();
            if (init && isClockMuxExpr(*init))
                return true;
        } else if (member.kind == slang::ast::SymbolKind::Instance) {
            const auto& grandchild = member.as<slang::ast::InstanceSymbol>();
            for (const auto* conn : grandchild.getPortConnections()) {
                if (!conn || conn->port.kind != slang::ast::SymbolKind::Port)
                    continue;
                const auto& inner = conn->port.as<slang::ast::PortSymbol>();
                if (inner.direction != slang::ast::ArgumentDirection::Out)
                    continue;
                const auto* outside = outputConnection(*conn);
                if (outside && namedSignal(*outside) == internal &&
                    childDrivesPortCombinationally(grandchild, inner, safe_mux_cells))
                    return true;
            }
        }
    }
    return false;
}

std::string_view driverPath(const ClockDatabase& db, const ClockSource& source) {
    const auto it = db.event_drivers.find(source.origin_signal);
    return it == db.event_drivers.end() ? source.origin_signal : it->second;
}

// `clock_names` has the name of each net that a clock can run on.
void scanInstanceForUnsafeClockDrivers(const slang::ast::InstanceSymbol& inst, ClockDatabase& clock_db,
                                       const std::unordered_set<std::string>& safe_mux_cells,
                                       const std::unordered_set<std::string>& clock_names) {
    using slang::ast::Expression;

    // Track wires driven by safe-cell instance outputs so we do NOT flag
    // them even if a continuous assign cosmetically looks like a comb.
    // Catches `BUFGCTRL u_mux (.O(clk_mux), ...);` where clk_mux later
    // drives flops.
    std::unordered_set<std::string> safe_driven_wires;
    auto eachOutput = [](const slang::ast::InstanceSymbol& child, const auto& visit) {
        for (const auto* conn : child.getPortConnections()) {
            if (!conn || conn->port.kind != slang::ast::SymbolKind::Port)
                continue;
            const auto& port = conn->port.as<slang::ast::PortSymbol>();
            const auto* outside =
                port.direction == slang::ast::ArgumentDirection::Out ? outputConnection(*conn) : nullptr;
            if (outside)
                visit(port, *outside);
        }
    };
    eachMember(inst.body, [&](const slang::ast::Symbol& member) {
        const auto* child = member.as_if<slang::ast::InstanceSymbol>();
        if (child && safe_mux_cells.contains(std::string(child->getDefinition().name)))
            eachOutput(*child,
                       [&](const auto&, const Expression& wire) { safe_driven_wires.insert(eventSignalPath(wire)); });
    });

    auto mayBeClock = [&](const Expression& target) {
        const auto* wire = targetSignal(target);
        return wire && clock_names.contains(std::string(wire->name));
    };
    auto markPath = [&](const std::string& path) {
        if (path.empty() || safe_driven_wires.contains(path))
            return;
        // A port of the top is known by its name. A wire below it can have the same name.
        const auto below_top = path.substr(path.find('.') + 1);
        for (auto& src : clock_db.sources) {
            auto part = driverPath(clock_db, *src);
            if (!part.starts_with(path) && !part.starts_with(below_top))
                continue;
            part.remove_prefix(part.starts_with(path) ? path.size() : below_top.size());
            // The clock can run on an element or a field of a wire that is driven as a whole.
            if (!part.empty() && part.front() != '[' && part.front() != '.')
                continue;
            const auto pin = path + std::string(part);
            const auto net = clock_db.net_by_path.find(pin);
            if (net != clock_db.net_by_path.end() && net->second->source != src.get())
                continue;
            const auto branch = clock_db.gate_branches.find(pin);
            if (branch != clock_db.gate_branches.end() && branch->second.gated)
                continue;
            // Skip SDC-declared clocks: a user that wrote
            // create_generated_clock for this signal asserts it is a
            // properly modelled clock and the synthesis flow will
            // honour it. Same for Primary (top-port) clocks -- if a
            // continuous assign drives a top port that's a degenerate
            // case outside this rule's scope.
            if (src->type == ClockSource::Type::Generated || src->type == ClockSource::Type::Primary)
                continue;
            src->is_unsafe_comb_clock = true;
        }
    };
    auto markUnsafe = [&](const Expression& target) {
        const auto* slice = target.as_if<slang::ast::RangeSelectExpression>();
        const auto range = slice ? selectedIndices(target, slice->value()) : std::nullopt;
        const auto path = eventSignalPath(range ? slice->value() : target);
        if (path.empty()) // The index of a loop can take any part of the net.
            markPath(targetSignal(target)->getHierarchicalPath());
        else if (!range)
            markPath(path);
        else
            for (auto i = range->lower(); i <= range->upper(); i++)
                markPath(path + "[" + std::to_string(i) + "]");
    };

    eachMember(inst.body, [&](const slang::ast::Symbol& member) {
        if (const auto* net = member.as_if<slang::ast::NetSymbol>()) {
            const auto* value = net->getInitializer();
            if (value && clock_names.contains(std::string(net->name)) && isCombDriverExpr(*value, inst))
                markPath(net->getHierarchicalPath());
        } else if (const auto* gate = member.as_if<slang::ast::PrimitiveInstanceSymbol>();
                   gate && isParityGate(*gate)) {
            for (const auto* pin : primitiveOutputs(*gate))
                if (pin)
                    markPath(clock_detail::clockPath(*pin));
        } else if (const auto* continuous = member.as_if<slang::ast::ContinuousAssignSymbol>()) {
            // `assign <clock_lhs> = <comb_rhs>;`
            const auto* assign = continuous->getAssignment().as_if<slang::ast::AssignmentExpression>();
            if (!assign)
                return;
            splitAssignmentTargets(*assign, [&](const auto&, const auto&, const Expression& target, const auto* value) {
                if (mayBeClock(target) && isCombDriverExpr(value ? *value : assign->right(), inst))
                    markUnsafe(target);
            });
        } else if (const auto* block = member.as_if<slang::ast::ProceduralBlockSymbol>()) {
            using enum slang::ast::ProceduralBlockKind;
            const auto* timed = block->getBody().as_if<slang::ast::TimedStatement>();
            if (block->procedureKind != AlwaysComb &&
                (block->procedureKind != Always || !timed || !levelSensitive(timed->timing)))
                return;
            std::vector<AssignInfo> writes;
            collectAssignments(block->getBody(), writes);
            for (const auto& write : writes)
                // An `if` or a `case` around the assignment selects a clock as `?:` does.
                if (mayBeClock(*write.target) && (!write.guards.empty() || isCombDriverExpr(*write.value, inst)))
                    markUnsafe(*write.target);
        } else if (const auto* child = member.as_if<slang::ast::InstanceSymbol>()) {
            // A connection expression can drive the sampled input pin directly.
            for (const auto* conn : child->getPortConnections()) {
                const auto* port = conn ? conn->port.as_if<slang::ast::PortSymbol>() : nullptr;
                if (!port || port->direction != slang::ast::ArgumentDirection::In || !port->internalSymbol ||
                    !clock_names.contains(std::string(port->internalSymbol->name)) ||
                    port->getType().getBitWidth() != 1)
                    continue;
                if (const auto* actual = conn->getExpression(); actual && isCombDriverExpr(*actual, inst))
                    markPath(port->internalSymbol->getHierarchicalPath());
            }
            // A clock net driven by the output of a child instance whose own body
            // muxes clocks with `sel ? a : b` is just as glitch-prone as a local
            // assign. Registered glitch-free mux cells (--glitch-free-mux-cell /
            // --cdc-config) are the trusted exception.
            eachOutput(*child, [&](const slang::ast::PortSymbol& port, const Expression& wire) {
                if (mayBeClock(wire) && childDrivesPortCombinationally(*child, port, safe_mux_cells))
                    markUnsafe(wire);
            });
            scanInstanceForUnsafeClockDrivers(*child, clock_db, safe_mux_cells, clock_names);
        }
    });
}

} // namespace

void ClockTreeAnalyzer::detectUnsafeCombClocks() {
    std::unordered_set<std::string> clock_names;
    for (const auto& src : clock_db_.sources) {
        clock_names.insert(src->name);
        // The net can be any part of the path: the clock `top.g.ck[0].a` runs on a field of `ck`.
        const auto path = driverPath(clock_db_, *src);
        for (size_t begin = 0; begin < path.size();) {
            const auto end = std::min(path.find('.', begin), path.size());
            clock_names.emplace(path.substr(begin, std::min(path.find('[', begin), end) - begin));
            begin = end + 1;
        }
    }
    auto& root = compilation_.getRoot();
    for (auto* inst : root.topInstances) {
        if (!inst) continue;
        scanInstanceForUnsafeClockDrivers(*inst, clock_db_, safe_mux_cells_, clock_names);
    }
}

// Resolve an SDC path or a report endpoint against the elaborated hierarchy.
// A name can select an array element before a struct field or instance port.
clock_detail::StaticTarget clock_detail::resolveTarget(std::span<const slang::ast::InstanceSymbol* const> tops,
                                                       std::string_view target) {
    std::vector<std::string> parts;
    std::string current;
    int bracketDepth = 0;
    for (const char ch : target) {
        if (ch == '[')
            ++bracketDepth;
        else if (ch == ']' && bracketDepth > 0)
            --bracketDepth;
        if (bracketDepth == 0 && (ch == '/' || ch == '.')) {
            parts.push_back(std::move(current));
            current.clear();
        } else {
            current += ch;
        }
    }
    parts.push_back(std::move(current));

    // "name[1][2]" -> base "name", indices {1, 2}; nullopt when an index
    // is not a plain integer (a parameter name, a range, ...).
    auto splitIndices = [](const std::string& part, std::string& base) -> std::optional<std::vector<int32_t>> {
        std::vector<int32_t> indices;
        const auto bracket = part.find('[');
        base = part.substr(0, bracket);
        for (size_t pos = bracket; pos < part.size();) {
            if (part[pos] != '[')
                return std::nullopt;
            const auto close = part.find(']', pos);
            if (close == std::string::npos)
                return std::nullopt;
            const std::string text = part.substr(pos + 1, close - pos - 1);
            if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos || text.size() > 9)
                return std::nullopt;
            indices.push_back(static_cast<int32_t>(std::stol(text)));
            pos = close + 1;
        }
        return indices;
    };

    bool uncheckable = false;
    for (const auto* top : tops) {
        if (!top)
            continue;
        const slang::ast::Scope* scope = &top->body;
        const size_t first = parts.size() > 1 && parts.front() == top->name ? 1 : 0;
        for (size_t i = first; i < parts.size() && scope; ++i) {
            std::string base;
            const auto indices = splitIndices(parts[i], base);
            const bool last = i + 1 == parts.size();
            if (!indices && !last) {
                uncheckable = true;
                break;
            }
            const slang::ast::Symbol* symbol = base.empty() ? nullptr : scope->find(base);
            if (!symbol)
                break;
            const auto* port = symbol->as_if<slang::ast::PortSymbol>();
            const auto* type = port                        ? &port->getType()
                               : symbol->getDeclaredType() ? &symbol->getDeclaredType()->getType()
                                                           : nullptr;
            if (last) {
                if (!indices || indices->size() > 1)
                    return {.uncheckable = true};
                if (indices->empty())
                    return {symbol};
                if (!type || !type->hasFixedRange())
                    return {.uncheckable = true};
                if (type->getFixedRange().containsPoint(indices->front()))
                    return {symbol};
                break;
            }
            // A field lives in the canonical struct type's scope, even
            // when the port or a containing field uses a typedef.
            if (type) {
                for (const auto index : *indices) {
                    if (!type || !type->hasFixedRange() || !type->getFixedRange().containsPoint(index)) {
                        type = nullptr;
                        break;
                    }
                    type = type->getArrayElementType();
                }
                scope = type && type->isStruct() ? type->getCanonicalType().as_if<slang::ast::Scope>() : nullptr;
                continue;
            }
            for (const auto index : *indices) {
                if (!symbol)
                    break;
                if (symbol->kind == slang::ast::SymbolKind::GenerateBlockArray) {
                    const slang::ast::Symbol* entry = nullptr;
                    for (const auto* candidate : symbol->as<slang::ast::GenerateBlockArraySymbol>().entries) {
                        if (candidate && candidate->arrayIndex && candidate->arrayIndex->as<int32_t>() == index) {
                            entry = candidate;
                            break;
                        }
                    }
                    symbol = entry;
                } else if (symbol->kind == slang::ast::SymbolKind::InstanceArray) {
                    const auto& array = symbol->as<slang::ast::InstanceArraySymbol>();
                    symbol = array.range.containsPoint(index)
                                 ? array.elements[static_cast<size_t>(array.range.translateIndex(index))]
                                 : nullptr;
                } else {
                    symbol = nullptr;
                }
            }
            if (!symbol)
                break;
            if (symbol->kind == slang::ast::SymbolKind::Instance)
                scope = &symbol->as<slang::ast::InstanceSymbol>().body;
            else if (symbol->kind == slang::ast::SymbolKind::GenerateBlock)
                scope = &symbol->as<slang::ast::GenerateBlockSymbol>();
            else
                scope = nullptr;
        }
    }
    if (uncheckable)
        return {.uncheckable = true};
    return {};
}

std::vector<SdcDiagnostic> ClockTreeAnalyzer::checkSdcTargets() const {
    auto diagnostics = case_diagnostics_;
    if (!sdc_)
        return diagnostics;

    auto check = [&](const char* command, const std::string& name, const std::string& kind, const std::string& target,
                     size_t line) {
        // Wildcards and unparsed selectors are outside the static subset; the
        // parser keeps them verbatim, so only plain object names are checked.
        if (target.empty() || kind.empty() || target.front() == '[' ||
            target.find_first_of("*?{} \t$") != std::string::npos)
            return;
        const auto match = clock_detail::resolveTarget(compilation_.getRoot().topInstances, target);
        if (!match.symbol && !match.uncheckable)
            diagnostics.push_back({line, std::string(command) + " '" + name + "': get_" + kind + " '" + target +
                                             "' matches no port, pin, or net in the design"});
    };
    for (const auto& clock : sdc_->clocks)
        check(sdc_->sgdc ? "clock" : "create_clock", clock.name, clock.target_kind, clock.target, clock.line);
    for (const auto& reset : sdc_->resets)
        check("reset", reset.path, "pins", reset.path, reset.line);
    for (const auto& clock : sdc_->generated_clocks)
        check("create_generated_clock", clock.name, clock.target_kind, clock.target, clock.line);
    return diagnostics;
}

void ClockTreeAnalyzer::analyze() {
    skipped_sdc_relationship_groups_ = 0;
    // Phase 1a: Identify clock sources
    if (sdc_) {
        importSdcClocks();
    }
    autoDetectClockPorts();

    // Phase 1b: Propagate through hierarchy
    propagateTransparentAliases();
    propagateFromRoot();

    // Phase 1b+: Detect PLL/MMCM outputs and clock gates
    detectPLLOutputs();
    detectClockGates();
    propagateGeneratedPeriods();

    // Phase 1c: Register relationships
    if (sdc_) {
        importSdcRelationships();
    }
    inferRelationships();
}

// ── Phase 1a: Source identification ──

static std::string scopedClockPath(std::string name, const std::string& top) {
    std::replace(name.begin(), name.end(), '/', '.');
    return name.starts_with(top + ".") ? name : top + "." + name;
}

void ClockTreeAnalyzer::importSdcClocks() {
    // A YAML output and an SDC pin can describe the same physical clock.
    // Keep the existing object so both sets of constraints reach its FFs.
    const auto tops = compilation_.getRoot().topInstances;
    std::unordered_map<std::string, ClockSource*> yaml;
    const std::string top = tops.size() == 1 ? std::string(tops.front()->name) : "";
    for (const auto& source : clock_db_.sources)
        if (source->declaration == ClockSource::Declaration::Yaml)
            yaml.emplace(scopedClockPath(source->origin_signal, top), source.get());
    auto addClock = [&](std::unique_ptr<ClockSource> source) {
        auto entry = yaml.extract(scopedClockPath(source->origin_signal, top));
        if (entry.empty())
            return clock_db_.addSource(std::move(source));
        auto* existing = entry.mapped();
        source->yaml_signal = existing->name;
        if (!source->period_ns && source->type == ClockSource::Type::Primary)
            source->period_ns = existing->period_ns;
        *existing = std::move(*source);
        return existing;
    };

    for (auto& clk : sdc_->clocks) {
        auto src = std::make_unique<ClockSource>();
        src->declaration = sdc_->sgdc ? ClockSource::Declaration::Sgdc : ClockSource::Declaration::Sdc;
        src->sgdc_domain = clk.sgdc_domain;
        src->sgdc_edges = clk.sgdc_edges;
        src->id = (sdc_->sgdc ? "sgdc_" : "sdc_") + clk.name;
        src->name = clk.name;
        src->type = ClockSource::Type::Primary;
        if (clk.period && std::isfinite(*clk.period) && *clk.period > 0)
            src->period_ns = clk.period;
        src->origin_signal = clk.target;
        addClock(std::move(src));
    }

    generated_.clear();
    for (auto& gen : sdc_->generated_clocks) {
        auto src = std::make_unique<ClockSource>();
        src->declaration = ClockSource::Declaration::Sdc;
        src->id = "sdc_gen_" + gen.name;
        src->name = gen.name;
        src->type = ClockSource::Type::Generated;
        src->origin_signal = gen.target;
        src->divide_by = gen.divide_by;
        src->multiply_by = gen.multiply_by;
        src->invert = gen.invert;
        src->duty_cycle_specified = gen.duty_cycle_specified;

        generated_.push_back(addClock(std::move(src)));
    }
}

void ClockTreeAnalyzer::resolveSdcMasters() {
    // Resolve after all generated sources exist so a child can precede its
    // master in SDC. Ambiguous names, invalid ratios, and master cycles are
    // left unlinked rather than creating a false related-clock relationship.
    std::unordered_map<ClockSource*, ClockSource*> proposed;
    for (size_t i = 0; i < generated_.size(); ++i) {
        auto* child = generated_[i];
        const auto& gen = sdc_->generated_clocks[i];
        const auto& sourceName = gen.source_clock;
        if (sourceName.empty() || child->divide_by <= 0 || child->multiply_by <= 0)
            continue;
        ClockSource* candidate = nullptr;
        bool ambiguous = false;
        auto accept = [&](ClockSource* source) {
            if (candidate && candidate != source)
                ambiguous = true;
            candidate = source;
        };
        // get_clocks names a declaration. Object selectors name physical
        // paths, including input pins reached through transparent wiring.
        if (gen.source_kind.empty() || gen.source_kind == "clocks") {
            for (const auto& source : clock_db_.sources) {
                if (gen.source_kind == "clocks" && source->declaration != ClockSource::Declaration::Sdc)
                    continue;
                if (source->name == sourceName || (gen.source_kind.empty() && source->origin_signal == sourceName))
                    accept(source.get());
            }
        } else {
            for (const auto* top : compilation_.getRoot().topInstances) {
                const auto path = scopedClockPath(sourceName, std::string(top->name));
                if (auto net = clock_db_.net_by_path.find(path); net != clock_db_.net_by_path.end())
                    accept(net->second->source);
            }
        }
        if (!ambiguous && candidate)
            proposed[child] = candidate;
    }
    for (const auto& [child, candidate] : proposed) {
        std::unordered_set<ClockSource*> visited;
        ClockSource* current = child;
        ClockSource* terminal = nullptr;
        while (current && visited.insert(current).second) {
            if (auto next = proposed.find(current); next != proposed.end()) {
                current = next->second;
            } else if (current->master) {
                current = current->master;
            } else {
                terminal = current;
                current = nullptr;
            }
        }
        const bool validTerminal =
            terminal && (terminal->type != ClockSource::Type::Generated ||
                         (terminal->period_ns && std::isfinite(*terminal->period_ns) && *terminal->period_ns > 0));
        if (!current && validTerminal)
            child->master = candidate;
    }
}

void ClockTreeAnalyzer::propagateGeneratedPeriods() {
    // Period is timing context, not proof of a stable capture window. Only a
    // finite positive master period and ratio support a derived value.
    for (size_t iteration = 0; iteration < clock_db_.sources.size(); ++iteration) {
        bool changed = false;
        for (const auto& source : clock_db_.sources) {
            if (source->type != ClockSource::Type::Generated || source->period_ns || !source->master ||
                !source->master->period_ns || source->divide_by <= 0 || source->multiply_by <= 0)
                continue;
            const double period = *source->master->period_ns * static_cast<double>(source->divide_by) /
                                  static_cast<double>(source->multiply_by);
            if (std::isfinite(period) && period > 0) {
                source->period_ns = period;
                changed = true;
            }
        }
        if (!changed)
            break;
    }
}

void ClockTreeAnalyzer::autoDetectClockPorts() {
    // Elaborated tops only: root.members() also holds slang's placeholder
    // instances of modules nothing instantiates (under --top, the other
    // modules of the same file); their ports are not design clocks.
    for (const auto* top : compilation_.getRoot().topInstances) {
        if (!top)
            continue;
        const auto& inst = *top;
        for (auto& port_member : inst.body.members()) {
            if (port_member.kind != slang::ast::SymbolKind::Port)
                continue;

            auto& port = port_member.as<slang::ast::PortSymbol>();
            // An output can export an internal clock through an alias.
            // Seeding it here would mask the actual source on that wire.
            if (port.direction == slang::ast::ArgumentDirection::Out)
                continue;
            std::string port_name(port.name);

            // Reject reset-shaped names even when they technically
            // match isClockName ("clk_rst_n", "ck_reset_n", etc.).
            // The reset-pattern is the dominant semantic -- treating
            // such a port as a clock source produces phantom domains
            // that suppress real CDC crossings.
            if (isClockName(port_name) && !isResetName(port_name)) {
                // Check if SDC already defined this clock
                bool already_defined = false;
                for (auto& src : clock_db_.sources) {
                    const std::string topName(inst.name);
                    if (scopedClockPath(src->origin_signal, topName) == topName + "." + port_name) {
                        already_defined = true;
                        break;
                    }
                }
                if (!already_defined) {
                    auto src = std::make_unique<ClockSource>();
                    src->id = "auto_" + port_name;
                    src->name = port_name;
                    src->type = ClockSource::Type::AutoDetected;
                    src->origin_signal = port_name;
                    clock_db_.addSource(std::move(src));
                }
            }
        }
    }
}

// ── Phase 1b: Hierarchical propagation ──

// Extract a parent-scope signal path from a port connection expression.
static std::string extractSignalNameFromExpr(const slang::ast::Expression& expr) {
    if (expr.kind == slang::ast::ExpressionKind::Conversion)
        return extractSignalNameFromExpr(expr.as<slang::ast::ConversionExpression>().operand());
    // Output port connections are modeled as Assignment: wire = port_internal
    if (expr.kind == slang::ast::ExpressionKind::Assignment) {
        auto& assign = expr.as<slang::ast::AssignmentExpression>();
        return extractSignalNameFromExpr(assign.left());
    }
    return extractSignalName(expr);
}

static ClockSource* rootSource(ClockSource* source) {
    std::unordered_set<ClockSource*> visited;
    while (source && source->master) {
        if (!visited.insert(source).second)
            return nullptr;
        source = source->master;
    }
    return source;
}

// Alias edges must use the signal's declaring scope. A reference inside a
// generate block can name a port declared on the enclosing module, while a
// clock net declared inside the block needs its generated path.
static std::string extractSignalPathFromExpr(const slang::ast::Expression& expr, const std::string& scope_path) {
    using EK = slang::ast::ExpressionKind;
    if (const auto* inside = modportValue(expr))
        return extractSignalPathFromExpr(*inside, scope_path);
    if (const auto* symbol = namedSignal(expr)) {
        auto path = symbol->getHierarchicalPath();
        return path.empty() ? scope_path + "." + std::string(symbol->name) : path;
    }
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        const auto base = extractSignalPathFromExpr(member.value(), scope_path);
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == EK::Conversion)
        return extractSignalPathFromExpr(expr.as<slang::ast::ConversionExpression>().operand(), scope_path);
    if (expr.kind == EK::Assignment)
        return extractSignalPathFromExpr(expr.as<slang::ast::AssignmentExpression>().left(), scope_path);
    return {};
}

struct SignalRef {
    std::string name; // without its scope
    std::string path;
    bool by_path = false; // as in `bus.clk`, or declared in a generate block
};

// The signal that `expr` names in a scope. Empty for another expression.
static SignalRef signalNamedBy(const slang::ast::Expression& expr, const std::string& scope_path,
                               bool by_path = false) {
    if (auto name = extractSignalNameFromExpr(expr); !by_path && !name.empty()) {
        // A generate block can name a signal of the module around it.
        const auto* connection = expr.as_if<slang::ast::AssignmentExpression>(); // of an output port
        const auto& signal = connection ? connection->left() : expr;
        const auto* scope = targetSignal(signal)->getParentScope();
        return {std::move(name), eventSignalPath(signal),
                scope && scope->asSymbol().kind == slang::ast::SymbolKind::GenerateBlock};
    }
    auto path = extractSignalPathFromExpr(expr, scope_path);
    return {path.substr(path.rfind('.') + 1), path, true};
}

static std::string directAliasPathFromExpr(const slang::ast::Expression& value, const std::string& scope_path) {
    using EK = slang::ast::ExpressionKind;
    const auto& expr = throughGetters(value);
    if (const auto* inside = modportValue(expr))
        return directAliasPathFromExpr(*inside, scope_path);
    if (expr.kind == EK::Conversion) {
        const auto& conversion = expr.as<slang::ast::ConversionExpression>();
        if (!expr.type || !conversion.operand().type ||
            expr.type->getBitWidth() != conversion.operand().type->getBitWidth() ||
            expr.type->isFourState() != conversion.operand().type->isFourState())
            return {};
        return directAliasPathFromExpr(conversion.operand(), scope_path);
    }
    if (expr.kind == EK::Assignment)
        return directAliasPathFromExpr(expr.as<slang::ast::AssignmentExpression>().left(), scope_path);
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = directAliasPathFromExpr(member.value(), scope_path);
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == EK::NamedValue || expr.kind == EK::HierarchicalValue) {
        const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::TypeParameter ||
            symbol.kind == slang::ast::SymbolKind::EnumValue)
            return {};
        return extractSignalPathFromExpr(expr, scope_path);
    }
    return {};
}

struct SelectedElementPath {
    std::string base;
    std::string bit;
};

static std::optional<SelectedElementPath> selectedIntegralElementPath(const slang::ast::Expression& expr,
                                                                      const std::string& scope_path) {
    using EK = slang::ast::ExpressionKind;
    if (const auto& value = throughGetters(expr); &value != &expr)
        return selectedIntegralElementPath(value, scope_path);
    if (const auto* inside = modportValue(expr))
        return selectedIntegralElementPath(*inside, scope_path);
    const slang::ast::Expression* selected = &expr;
    while (selected->kind == EK::Assignment || selected->kind == EK::Conversion) {
        if (selected->kind == EK::Assignment)
            selected = &selected->as<slang::ast::AssignmentExpression>().left();
        else {
            const auto& conversion = selected->as<slang::ast::ConversionExpression>();
            if (!selected->type || !conversion.operand().type ||
                selected->type->getBitWidth() != conversion.operand().type->getBitWidth() ||
                selected->type->isFourState() != conversion.operand().type->isFourState())
                return std::nullopt;
            selected = &conversion.operand();
        }
    }
    if (!selected->type || !selected->type->isIntegral())
        return std::nullopt;
    const bool singleBitPart = selected->kind == EK::RangeSelect && selected->type->getBitWidth() == 1;
    if (selected->kind != EK::ElementSelect && !singleBitPart)
        return std::nullopt;
    const auto& value = selectedBase(*selected);
    const auto index = selectedIndices(*selected, value);
    if (!index)
        return std::nullopt;
    auto base = extractSignalPathFromExpr(value, scope_path);
    if (base.empty())
        return std::nullopt;
    auto bit = base + "[" + std::to_string(index->left) + "]";
    return SelectedElementPath{std::move(base), std::move(bit)};
}

namespace clock_detail {
std::string clockPath(const slang::ast::Expression& expr, const std::string& path) {
    auto direct = directAliasPathFromExpr(expr, path);
    if (direct.empty()) {
        if (const auto selected = selectedIntegralElementPath(expr, path))
            return selected->bit;
    }
    return direct;
}
std::string oneBitInversionSource(const slang::ast::Expression& expr, const std::string& scope_path) {
    using EK = slang::ast::ExpressionKind;
    if (const auto& value = throughGetters(expr); &value != &expr)
        return oneBitInversionSource(value, scope_path);
    if (const auto* inside = modportValue(expr))
        return oneBitInversionSource(*inside, scope_path);
    const slang::ast::Expression* inverted = &expr;
    while (inverted->kind == EK::Conversion) {
        const auto& conversion = inverted->as<slang::ast::ConversionExpression>();
        if (!inverted->type || !conversion.operand().type || inverted->type->getBitWidth() != 1 ||
            conversion.operand().type->getBitWidth() != 1 ||
            inverted->type->isFourState() != conversion.operand().type->isFourState())
            return {};
        inverted = &conversion.operand();
    }
    const slang::ast::Expression* operand = nullptr;
    if (const auto* unary = inverted->as_if<slang::ast::UnaryExpression>()) {
        if (unary->op == slang::ast::UnaryOperator::BitwiseNot || unary->op == slang::ast::UnaryOperator::LogicalNot)
            operand = &unary->operand();
    } else if (const auto* equal = inverted->as_if<slang::ast::BinaryExpression>();
               equal && equal->op == slang::ast::BinaryOperator::Equality) {
        // `clk == 1'b0` has the value of `!clk`, for an unknown clock too.
        const auto* zero = equal->right().unwrapImplicitConversions().as_if<slang::ast::IntegerLiteral>();
        if (zero && bool(zero->getValue() == 0))
            operand = &equal->left().unwrapImplicitConversions();
    }
    if (!operand || !operand->type || operand->type->getBitWidth() != 1)
        return {};
    auto source = directAliasPathFromExpr(*operand, scope_path);
    if (!source.empty())
        return source;
    if (const auto selected = selectedIntegralElementPath(*operand, scope_path))
        return selected->bit;
    return {};
}

const slang::ast::SignalEventControl& clockEvent(const slang::ast::SignalEventControl& event,
                                                 const slang::ast::Scope** scope) {
    using namespace slang::ast;
    const auto* name = event.iffCondition ? nullptr : event.expr.as_if<ArbitrarySymbolExpression>();
    const auto* block = name ? name->symbol->as_if<ClockingBlockSymbol>() : nullptr;
    const auto* own = block ? block->getEvent().as_if<SignalEventControl>() : nullptr;
    if (own && scope)
        *scope = block->getParentScope();
    return own ? *own : event;
}

// The one bit that `expr` reads if `expr` is this bit or its inverse, because all else in it is constant.
static const slang::ast::Expression* onlyBit(const slang::ast::Expression& expr, bool& inverted) {
    using namespace slang::ast;
    const auto reads = expressionDependencies(expr);
    const Expression* bit = nullptr;
    if (reads.size() == 1)
        expr.visit(makeVisitor([&]<std::derived_from<Expression> E>(auto& self, const E& part) {
            if (clockPath(part) == reads[0])
                bit = &part;
            else
                self.visitDefault(part);
        }));
    const auto* signal = bit ? targetSignal(*bit) : nullptr;
    if (!signal || !signal->getType().isIntegral() || bit->type->getBitWidth() != 1)
        return nullptr;
    const slang::SVInt low(signal->getType().getBitWidth(), 0, signal->getType().isSigned());
    std::array<bool, 2> values{};
    for (const bool level : {false, true}) {
        EvalContext context(ASTContext(*signal->getParentScope(), LookupLocation::max));
        context.pushEmptyFrame();
        context.createLocal(signal, level ? ~low : low);
        const auto value = expr.eval(context);
        if (!value.isInteger() || value.integer().hasUnknown())
            return nullptr;
        values[level] = bool(value.integer()[0]);
    }
    if (values[0] == values[1])
        return nullptr;
    inverted ^= values[0];
    return bit;
}

const slang::ast::Expression& eventSignal(const slang::ast::Expression& expr, bool& inverted,
                                          const slang::ast::Scope** scope) {
    using slang::ast::UnaryOperator;
    const auto* clock = &runtimeDriver(expr, scope);
    while (true) {
        const auto* inside = modportValue(*clock);
        if (inside && scope) // the interface with the modport
            *scope = namedSignal(*clock)->getParentScope()->asSymbol().getParentScope();
        if (const auto* op = clock->as_if<slang::ast::UnaryExpression>();
            op && (op->op == UnaryOperator::BitwiseNot || op->op == UnaryOperator::LogicalNot) &&
            op->operand().type->getBitWidth() == 1) {
            inverted = !inverted;
            inside = &op->operand();
        }
        if (!inside && !targetSignal(*clock))
            inside = onlyBit(*clock, inverted);
        if (!inside)
            return *clock;
        clock = &runtimeDriver(*inside, scope);
    }
}

bool isOutside(const slang::ast::Expression& signal, const slang::ast::Scope& scope) {
    const auto* symbol = targetSignal(signal);
    const auto* owner = symbol ? symbol->getParentScope() : nullptr;
    const auto* instance = owner ? owner->getContainingInstance() : nullptr;
    return instance && instance != scope.getContainingInstance();
}

std::string eventLogic(const slang::ast::Expression& clock, const slang::ast::Scope& scope) {
    const auto* part = &clock;
    while (true) {
        if (const auto* field = part->as_if<slang::ast::MemberAccessExpression>())
            part = &field->value();
        else if (const auto* bit = part->as_if<slang::ast::ElementSelectExpression>();
                 bit && selectedIndices(*part, bit->value()))
            part = &bit->value();
        else
            break;
    }
    const slang::syntax::SyntaxNode* text = clock.syntax;
    if (namedSignal(*part) || !text)
        return {};
    // The same logic in two blocks is one clock, whatever its spaces, comments and outer parentheses are.
    while (const auto* inner = text->as_if<slang::syntax::ParenthesizedExpressionSyntax>())
        text = inner->expression;
    return scope.asSymbol().getHierarchicalPath() + ".(" +
           slang::syntax::SyntaxPrinter().setIncludeTrivia(false).print(*text).str() + ")";
}

static bool isCompileTimeValue(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    const slang::ast::Expression* current = &expr;
    while (current->kind == EK::Conversion || current->kind == EK::MemberAccess || current->kind == EK::ElementSelect ||
           current->kind == EK::RangeSelect) {
        if (current->kind == EK::Conversion)
            current = &current->as<slang::ast::ConversionExpression>().operand();
        else if (current->kind == EK::MemberAccess)
            current = &current->as<slang::ast::MemberAccessExpression>().value();
        else if (current->kind == EK::ElementSelect)
            current = &current->as<slang::ast::ElementSelectExpression>().value();
        else
            current = &current->as<slang::ast::RangeSelectExpression>().value();
    }
    if (current->kind != EK::NamedValue && current->kind != EK::HierarchicalValue)
        return false;
    const auto& symbol = current->as<slang::ast::ValueExpressionBase>().symbol;
    return symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::TypeParameter ||
           symbol.kind == slang::ast::SymbolKind::EnumValue;
}

std::vector<std::string> expressionDependencies(const slang::ast::Expression& expr, const std::string& scope_path) {
    std::vector<std::string> dependencies;
    auto add = [&](std::string path) {
        if (!path.empty())
            dependencies.push_back(std::move(path));
    };
    auto visitor = slang::ast::makeVisitor(
        [&](auto& self, const slang::ast::ElementSelectExpression& selected) {
            if (const auto path = selectedIntegralElementPath(selected, scope_path);
                path && !isCompileTimeValue(selected))
                add(path->bit);
            else
                self.visitDefault(selected);
        },
        [&](auto& self, const slang::ast::MemberAccessExpression& member) {
            if (!isCompileTimeValue(member)) {
                auto path = extractSignalPathFromExpr(member, scope_path);
                if (!path.empty()) {
                    add(std::move(path));
                    return;
                }
            }
            self.visitDefault(member);
        },
        [&](auto& self, const slang::ast::ValueExpressionBase& named) {
            if (const auto* inside = modportValue(named))
                inside->visit(self);
            else if (!isCompileTimeValue(named))
                add(extractSignalPathFromExpr(named, scope_path));
        },
        [&](auto&, const slang::ast::ArbitrarySymbolExpression& symbol) {
            if (symbol.symbol && symbol.symbol->kind != slang::ast::SymbolKind::Parameter &&
                symbol.symbol->kind != slang::ast::SymbolKind::TypeParameter &&
                symbol.symbol->kind != slang::ast::SymbolKind::EnumValue)
                add(symbol.symbol->getHierarchicalPath());
        },
        [&](auto& self, const slang::ast::ConditionalExpression& conditional) {
            if (const auto* known = conditional.knownSide())
                known->visit(self);
            else
                self.visitDefault(conditional);
        });
    expr.visit(visitor);
    std::sort(dependencies.begin(), dependencies.end());
    dependencies.erase(std::unique(dependencies.begin(), dependencies.end()), dependencies.end());
    return dependencies;
}

static bool doesNothing(const slang::ast::Statement& stmt) {
    using namespace slang::ast;
    if (const auto* block = stmt.as_if<BlockStatement>())
        return doesNothing(block->body);
    const auto* list = stmt.as_if<StatementList>();
    return stmt.kind == StatementKind::Empty ||
           (list && std::ranges::all_of(list->list, [](const auto* item) { return !item || doesNothing(*item); }));
}

const slang::ast::AssignmentExpression* soleUnconditionalAssignment(const slang::ast::Statement& stmt) {
    using SK = slang::ast::StatementKind;
    if (stmt.kind == SK::ExpressionStatement) {
        const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
        if (const auto& body = calledBody(stmt); &body != &stmt)
            return soleUnconditionalAssignment(body);
        return expr.kind == slang::ast::ExpressionKind::Assignment ? &expr.as<slang::ast::AssignmentExpression>()
                                                                   : nullptr;
    }
    if (stmt.kind == SK::Block)
        return soleUnconditionalAssignment(stmt.as<slang::ast::BlockStatement>().body);
    if (stmt.kind == SK::List) {
        const slang::ast::Statement* only = nullptr;
        for (const auto* item : stmt.as<slang::ast::StatementList>().list)
            if (item && !doesNothing(*item) && std::exchange(only, item))
                return nullptr;
        return only ? soleUnconditionalAssignment(*only) : nullptr;
    }
    return nullptr;
}

Latch latchOf(const slang::ast::ProceduralBlockSymbol& block) {
    using namespace slang::ast;
    const auto* body = &block.getBody();
    if (const auto* timed = body->as_if<TimedStatement>();
        timed && block.procedureKind == ProceduralBlockKind::Always && levelSensitive(timed->timing))
        body = &timed->stmt;
    else if (block.procedureKind != ProceduralBlockKind::AlwaysLatch)
        return {};
    body = &calledBody(*body);
    // A routine turns `if (open) q = d;` into `q = (open === 1'b1) ? d : q;`.
    const auto* hold = soleUnconditionalAssignment(*body);
    const auto* mux = hold && !hold->isCompound() && !hold->timingControl
                          ? hold->right().unwrapImplicitConversions().as_if<ConditionalExpression>()
                          : nullptr;
    if (mux && body != &block.getBody() && mux->conditions.size() == 1 && !mux->conditions.front().pattern) {
        const auto* test = mux->conditions.front().expr->as_if<BinaryExpression>();
        const auto* one =
            test && test->op == BinaryOperator::CaseEquality ? test->right().as_if<IntegerLiteral>() : nullptr;
        const auto held = clockPath(hold->left());
        if (one && bool(one->getValue() == 1) && !held.empty() && held == clockPath(mux->right()))
            return {&test->left(), &hold->left(), &mux->left()};
    }
    while (const auto* inner = body->as_if<BlockStatement>())
        body = &inner->body;
    const auto* test = body->as_if<ConditionalStatement>();
    if (!test || test->ifFalse || test->conditions.size() != 1 || test->conditions.front().pattern)
        return {};
    Latch latch{test->conditions.front().expr};
    if (const auto* write = soleUnconditionalAssignment(test->ifTrue);
        write && !write->timingControl && !write->isCompound()) {
        latch.target = &write->left();
        latch.value = &write->right();
    }
    return latch;
}

} // namespace clock_detail
using namespace clock_detail;

// Keep this proof separate from root provenance. A divider, mux, or
// unrecognized gate must never be traversed just because its root is known.
struct GatePaths {
    using Branch = ClockDatabase::GateBranch;
    std::unordered_map<std::string, Branch> parents;
    std::unordered_set<std::string> ambiguousRoutes;
    std::unordered_set<std::string> origins;
    std::unordered_map<std::string, std::string> lowLatches;
    struct AndGate {
        std::string output, lhs, rhs;
    };
    std::vector<AndGate> gates;

    void driver(const std::string& output, const std::string& input, bool gated = false) {
        auto [it, inserted] = parents.emplace(output, Branch{input, gated});
        if (!inserted) {
            ambiguousRoutes.insert(output);
            it->second.origin.clear();
        }
    }

    bool latch(const Latch& latch, const std::string& path) {
        if (!latch.target || !namedSignal(*latch.target) || latch.target->type->getBitWidth() != 1)
            return false;
        auto clock = oneBitInversionSource(*latch.open, path);
        auto held = directAliasPathFromExpr(*latch.target, path);
        if (clock.empty() || held.empty())
            return false;
        lowLatches[held] = clock;
        return true;
    }

    std::unordered_map<std::string, std::string> linkGates() {
        std::unordered_map<std::string, std::string> inputs;
        for (const auto& gate : gates) {
            auto matches = [&](const auto& held, const auto& clock) {
                const auto it = lowLatches.find(held);
                return it != lowLatches.end() && it->second == clock;
            };
            if (matches(gate.lhs, gate.rhs))
                driver(gate.output, gate.rhs, true);
            else if (matches(gate.rhs, gate.lhs))
                driver(gate.output, gate.lhs, true);
            else {
                driver(gate.output, {});
                continue;
            }
            if (!ambiguousRoutes.contains(gate.output))
                inputs.emplace(gate.output, parents.at(gate.output).origin);
        }
        return inputs;
    }

    void resolve(std::unordered_set<std::string>& events, ClockDatabase& db) {
        for (const auto& event : events) {
            std::unordered_set<std::string> seen;
            Branch branch{event, false};
            while (!branch.origin.empty() && !ambiguousRoutes.contains(branch.origin) &&
                   seen.insert(branch.origin).second) {
                if (origins.contains(branch.origin)) {
                    db.gate_branches.emplace(event, branch);
                    break;
                }
                auto it = parents.find(branch.origin);
                if (it == parents.end())
                    break;
                branch.gated |= it->second.gated;
                branch.origin = it->second.origin;
            }
        }
    }
};

// A fixed divide-by-two needs one unconditional inversion, optionally
// guarded by a matching asynchronous reset. Test actual declarations so
// a generate block need not own either the register or its clock.
static const slang::ast::Expression* recordToggle(const slang::ast::TimedStatement& timed,
                                                  std::map<std::string, std::string>& toggles) {
    using namespace slang::ast;
    const auto* body = &calledBody(timed.stmt);
    const auto* clock = timed.timing.as_if<SignalEventControl>();
    std::string resetTarget;
    if (const auto* list = timed.timing.as_if<EventListControl>()) {
        if (list->events.size() != 2)
            return nullptr;
        while (const auto* block = body->as_if<BlockStatement>())
            body = &block->body;
        const auto* cond = body->as_if<ConditionalStatement>();
        if (!cond || !cond->ifFalse || cond->conditions.size() != 1 || cond->conditions.front().pattern)
            return nullptr;
        const auto& guard = *cond->conditions.front().expr;
        auto reset = clockPath(guard);
        const bool activeLow = reset.empty();
        if (activeLow)
            reset = oneBitInversionSource(guard);
        if (reset.empty())
            return nullptr;
        for (const auto* item : list->events) {
            const auto* edge = item ? item->as_if<SignalEventControl>() : nullptr;
            if (!edge || edge->iffCondition)
                return nullptr;
            if (clockPath(edge->expr) == reset) {
                if (edge->edge != (activeLow ? EdgeKind::NegEdge : EdgeKind::PosEdge))
                    return nullptr;
            } else if (clock)
                return nullptr;
            else
                clock = edge;
        }
        const auto* clear = soleUnconditionalAssignment(cond->ifTrue);
        if (!clear || clear->isCompound() || clear->timingControl)
            return nullptr;
        const auto& value = clear->right().unwrapImplicitConversions();
        if (value.kind != ExpressionKind::IntegerLiteral && value.kind != ExpressionKind::UnbasedUnsizedIntegerLiteral)
            return nullptr;
        resetTarget = clockPath(clear->left());
        if (resetTarget.empty())
            return nullptr;
        body = cond->ifFalse;
    }
    if (!clock || clock->iffCondition || (clock->edge != EdgeKind::PosEdge && clock->edge != EdgeKind::NegEdge))
        return nullptr;
    const auto* write = soleUnconditionalAssignment(*body);
    if (!write || write->isCompound() || write->timingControl || write->left().type->getBitWidth() != 1)
        return nullptr;
    const auto inverted = oneBitInversionSource(write->right());
    if (inverted.empty() || (!resetTarget.empty() && inverted != resetTarget) || inverted != clockPath(write->left()))
        return nullptr;
    const auto master = clockPath(clock->expr);
    if (!master.empty() && !toggles.emplace(inverted, master).second)
        toggles[inverted].clear();
    return &write->left();
}

// A register or latch that divides or gates a clock, as the one block that may write it sees it.
struct ClockWriter {
    std::string path;
    const slang::ast::Expression* target;
    const slang::ast::ProceduralBlockSymbol* block;
};

// The paths of those that another block writes, too. An initial value is no second writer.
static std::set<std::string> writtenTwice(const slang::ast::RootSymbol& root, const std::vector<ClockWriter>& writers) {
    using namespace slang::ast;
    using Bits = std::pair<int64_t, int64_t>;
    constexpr Bits all{0, std::numeric_limits<int64_t>::max()};
    std::unordered_map<const ValueSymbol*, std::vector<std::pair<const ClockWriter*, Bits>>> owned;
    for (const auto& writer : writers)
        if (const auto* symbol = writtenVariable(*writer.target))
            owned[symbol].emplace_back(&writer, writtenBits(*writer.target).value_or(all));
    std::set<std::string> found;
    if (owned.empty())
        return found;
    auto mark = [&](const ValueSymbol* symbol, const Symbol& block, const std::vector<Bits>& written) {
        if (const auto it = owned.find(symbol); it != owned.end())
            for (const auto& [writer, bits] : it->second)
                if (writer->block != &block && std::ranges::any_of(written, [&](const Bits& part) {
                        return part.first < bits.second && bits.first < part.second;
                    }))
                    found.insert(writer->path);
    };
    auto visitor = makeVisitor(
        [](auto& self, const GenerateBlockSymbol& block) {
            if (!block.isUninstantiated)
                self.visitDefault(block);
        },
        [&](auto& self, const InstanceSymbol& inst) {
            // shortcut: a module can write all that a ref port names, look into it if one that only reads matters
            for (const auto* connection : inst.getPortConnections()) {
                const auto* port = connection->port.as_if<PortSymbol>();
                const auto* actual =
                    port && port->direction == ArgumentDirection::Ref ? connection->getExpression() : nullptr;
                if (actual)
                    mark(writtenVariable(*actual), inst, {writtenBits(*actual).value_or(all)});
            }
            self.visitDefault(inst);
        },
        [&](auto&, const ProceduralBlockSymbol& block) {
            if (block.procedureKind == ProceduralBlockKind::Initial ||
                block.procedureKind == ProceduralBlockKind::Final)
                return;
            // Collecting the writes of every block of a chip costs much more than this test.
            const auto& body = block.getBody();
            bool relevant = std::ranges::any_of(writtenByCalls(body, false),
                                                [&](const auto& write) { return owned.contains(write.symbol); });
            body.visit(makeVisitor([&](auto&, const ValueExpressionBase& value) {
                const auto it = relevant ? owned.end() : owned.find(writtenVariable(value));
                relevant |= it != owned.end() && std::ranges::any_of(it->second, [&](const auto& entry) {
                                return entry.first->block != &block;
                            });
            }));
            if (!relevant)
                return;
            std::vector<AssignInfo> writes;
            collectAssignments(body, writes);
            body.visit(makeVisitor([&](auto& self, const PatternCaseStatement& stmt) { // not collected above
                for (const auto& item : stmt.items)
                    collectAssignments(*item.stmt, writes);
                if (stmt.defaultCase)
                    collectAssignments(*stmt.defaultCase, writes);
                self.visitDefault(stmt);
            }));
            std::map<std::pair<const ValueSymbol*, std::string_view>, bool> followed;
            for (const auto& write : writes) {
                const auto* symbol = write.target ? writtenVariable(*write.target) : nullptr;
                if (!owned.contains(symbol))
                    continue;
                const auto [it, added] = followed.try_emplace({symbol, write.lhs_name}, true);
                if (added) {
                    const auto bits = bitsWrittenAs(write.lhs_name, *write.target, body, block);
                    it->second = bits.has_value();
                    if (bits)
                        mark(symbol, block, *bits);
                }
                if (!it->second)
                    mark(symbol, block, {writtenBits(*write.target).value_or(all)});
            }
            for (const auto& write : writtenByCalls(body, true))
                mark(write.symbol, block, {write.target ? writtenBits(*write.target).value_or(all) : all});
        });
    for (const auto* top : root.topInstances)
        if (top)
            top->visit(visitor);
    return found;
}

void ClockTreeAnalyzer::propagateTransparentAliases() {
    GatePaths branches;
    clock_db_.output_slice_aliases.clear();
    std::map<std::string, std::string> toggles;
    std::vector<ClockWriter> clockWriters;
    // Direct assignments and directed port connections form a clock-alias
    // graph. Compute it before the ordinary top-down walk so a clock-manager
    // output can reach a consumer declared earlier in its parent module.
    // Conditional, arithmetic, and gated expressions are deliberately absent.
    std::unordered_map<std::string, std::vector<std::string>> aliases;
    std::unordered_map<std::string, std::vector<std::string>> root_edges;
    std::unordered_map<std::string, std::vector<std::string>> selectedClockEdges;
    std::unordered_map<std::string, std::vector<std::string>> resetInversions;
    std::unordered_map<std::string, std::vector<std::string>> resetSelectedAliases;
    std::unordered_map<std::string, std::vector<std::string>> resetIndexedFieldAliases;
    std::unordered_map<std::string, ResetMuxInputs> resetMuxInputs;
    auto addAlias = [&](std::string from, std::string to, bool physical = true) {
        if (!from.empty() && !to.empty()) {
            if (physical) {
                branches.driver(to, from);
                aliases[from].push_back(to);
            } else {
                // A buffer model propagates clocks. Only its actual RTL can
                // establish a transparent data or reset connection.
                selectedClockEdges[from].push_back(to);
            }
            root_edges[std::move(from)].push_back(std::move(to));
        }
    };
    std::unordered_set<std::string> usedClocks;
    std::unordered_set<std::string> fallingEvents;
    std::unordered_set<std::string> outputNets;
    // Plain always blocks can sample a gated RAM clock, but a simulation
    // helper must not cause its parent port to become a clock source.
    std::unordered_set<std::string> plainEvents;
    std::unordered_set<std::string> computedClocks;
    // Report a fixed scalar lane by its declared index. This extra evidence
    // must not connect clock domains or propagate a reset declaration.
    auto outputLane = [&](const slang::ast::Expression& expr, const std::string& path) -> std::string {
        using namespace slang::ast;
        if (!sdc_ || sdc_->resets.empty())
            return {};
        const auto* assign = expr.as_if<AssignmentExpression>();
        const auto& value = assign ? assign->left() : expr;
        const auto* part = value.as_if<RangeSelectExpression>();
        const auto* bit = value.as_if<ElementSelectExpression>();
        if ((!part && !bit) || value.type->getBitWidth() != 1)
            return {};
        const auto& base = part ? part->value() : bit->value();
        if (!namedSignal(base) || !base.type->isSimpleBitVector())
            return {};
        const auto range = selectedIndices(value, base);
        const auto name = directAliasPathFromExpr(base, path);
        if (!range || range->width() != 1 || name.empty())
            return {};
        return name + "[" + std::to_string(range->right) + "]";
    };
    // A net declaration assignment and a continuous assignment are the
    // same connection. Keep clock bits distinct when a concatenation
    // constructs a packed clock bus or a bundle of one-bit fields.
    auto recordDriver = [&](const std::string& lhs, const slang::ast::Type& type, const slang::ast::Expression& value,
                            const std::string& path) {
        using namespace slang::ast;
        if (lhs.empty())
            return;
        const auto input = clockPath(value, path);
        addAlias(input, lhs);
        const auto& rhs = value.unwrapImplicitConversions();
        if (input.empty() && type.getBitWidth() == 1) {
            if (auto lane = outputLane(value, path); !lane.empty())
                clock_db_.output_slice_aliases.emplace_back(std::move(lane), lhs);
            const auto* op = rhs.as_if<BinaryExpression>();
            if (op && op->op == BinaryOperator::BinaryAnd && op->left().type->getBitWidth() == 1 &&
                op->right().type->getBitWidth() == 1)
                branches.gates.push_back({lhs, clockPath(op->left(), path), clockPath(op->right(), path)});
            else
                branches.driver(lhs, {});
        }
        if (rhs.kind != ExpressionKind::Concatenation || !type.isIntegral() || !type.hasFixedRange() ||
            type.getBitWidth() != rhs.type->getBitWidth())
            return;
        const auto operands = rhs.as<ConcatenationExpression>().operands();
        if (operands.size() != type.getBitWidth())
            return;
        if (const auto* bundle = type.getCanonicalType().as_if<PackedStructType>()) {
            for (const auto& field : bundle->membersOfType<FieldSymbol>()) {
                if (field.getType().getBitWidth() == 1 && field.bitOffset < operands.size())
                    addAlias(clockPath(*operands[operands.size() - 1 - field.bitOffset], path),
                             lhs + "." + std::string(field.name));
            }
        } else {
            auto range = type.getFixedRange();
            if (range.fullWidth() != type.getBitWidth())
                return;
            int64_t index = range.left;
            for (const auto* operand : operands) {
                addAlias(clockPath(*operand, path), lhs + "[" + std::to_string(index) + "]");
                index += range.left > range.right ? -1 : 1;
            }
        }
    };
    auto recordResetInversion = [&](const slang::ast::AssignmentExpression& expr, const std::string& path) {
        if (expr.isNonBlocking() || expr.isCompound() || expr.timingControl || !expr.left().type ||
            expr.left().type->getBitWidth() != 1)
            return;
        auto lhs = directAliasPathFromExpr(expr.left(), path);
        if (lhs.empty())
            return;
        auto source = oneBitInversionSource(expr.right(), path);
        if (!source.empty())
            resetInversions[std::move(source)].push_back(std::move(lhs));
    };

    // Split targets and primitive terminals can drive a net even when
    // there is no direct alias edge for the assignment.
    auto opaque = [&](const slang::ast::Expression& expr, const std::string& path) {
        for (const auto& net : expressionDependencies(expr, path))
            branches.ambiguousRoutes.insert(net);
    };

    auto visitScope = [&](auto&& self, const slang::ast::Scope& scope, const std::string& path,
                          const std::string& parent_path, const slang::ast::InstanceSymbol* inst) -> void {
        if (inst && !parent_path.empty()) {
            const std::string definition(inst->getDefinition().name);
            if (definition == "prim_clock_buf" || definition == "prim_generic_clock_buf") {
                addAlias(path + ".clk_i", path + ".clk_o", false);
            } else if (definition == "prim_clock_mux2" || definition == "prim_generic_clock_mux2") {
                auto hasPort = [&](const char* name, slang::ast::ArgumentDirection direction) {
                    for (const auto* member : inst->body.getPortList()) {
                        if (!member || member->kind != slang::ast::SymbolKind::Port || member->name != name)
                            continue;
                        const auto& port = member->as<slang::ast::PortSymbol>();
                        return port.direction == direction && port.getType().getBitWidth() == 1;
                    }
                    return false;
                };
                if (hasPort("clk0_i", slang::ast::ArgumentDirection::In) &&
                    hasPort("clk1_i", slang::ast::ArgumentDirection::In) &&
                    hasPort("sel_i", slang::ast::ArgumentDirection::In) &&
                    hasPort("clk_o", slang::ast::ArgumentDirection::Out)) {
                    resetMuxInputs.emplace(path + ".clk_o",
                                           ResetMuxInputs{path + ".clk0_i", path + ".clk1_i", path + ".sel_i"});
                }
            } else if (definition == "prim_clock_gating" || definition == "prim_generic_clock_gating" ||
                       definition == "prim_clock_gating_sync" || definition == "prim_clock_div") {
                // Gate/divider output shares an origin, not a clock domain.
                // This edge is never added to the transparent alias graph.
                if (definition == "prim_clock_div") {
                    branches.origins.insert(path + ".clk_o");
                    // A divider name cannot establish which input clocks the output.
                    const bool otherClock = std::ranges::any_of(inst->body.getPortList(), [&](const auto* port) {
                        return port && port->name != "clk_i" && isPortUsedAsClock(*inst, std::string(port->name));
                    });
                    if (!otherClock && isPortUsedAsClock(*inst, "clk_i"))
                        root_edges[path + ".clk_i"].push_back(path + ".clk_o");
                } else {
                    root_edges[path + ".clk_i"].push_back(path + ".clk_o");
                }
            }
            for (auto* conn : inst->getPortConnections()) {
                if (!conn || conn->port.kind != slang::ast::SymbolKind::Port)
                    continue;
                const auto* expr = connectionOf(*inst, *conn);
                if (!expr)
                    continue;
                const auto& port = conn->port.as<slang::ast::PortSymbol>();
                // The module knows its port `.ck(clk)` as clk.
                const auto* part = port.getInternalExpr();
                const slang::ast::Symbol& inside = port.internalSymbol && !part ? *port.internalSymbol : port;
                auto inner = part ? clockPath(*part, path) : std::string{};
                if (inner.empty())
                    inner = path + "." + std::string(inside.name);
                auto outer = directAliasPathFromExpr(*expr, parent_path);
                const auto selectedBit = outer.empty() && port.getType().getBitWidth() == 1
                                             ? selectedIntegralElementPath(*expr, parent_path)
                                             : std::nullopt;
                if (outer.empty() && port.getType().getBitWidth() == 1 &&
                    expr->type->isFourState() == port.getType().isFourState()) {
                    if (auto lane = outputLane(*expr, parent_path); !lane.empty()) {
                        if (port.direction == slang::ast::ArgumentDirection::In)
                            clock_db_.output_slice_aliases.emplace_back(std::move(lane), inner);
                        else if (port.direction == slang::ast::ArgumentDirection::Out)
                            clock_db_.output_slice_aliases.emplace_back(inner, std::move(lane));
                    }
                }
                if (selectedBit) {
                    if (port.direction == slang::ast::ArgumentDirection::In) {
                        // Keep the aggregate candidate for a vector FF driving
                        // the bit, plus its separate indexed FF candidate.
                        resetSelectedAliases[selectedBit->base].push_back(inner);
                        resetSelectedAliases[selectedBit->bit].push_back(inner);
                        branches.driver(inner, selectedBit->bit);
                        selectedClockEdges[selectedBit->bit].push_back(inner);
                        root_edges[selectedBit->bit].push_back(inner);
                    } else if (port.direction == slang::ast::ArgumentDirection::Out) {
                        resetSelectedAliases[inner].push_back(selectedBit->bit);
                        branches.driver(selectedBit->bit, inner);
                        selectedClockEdges[inner].push_back(selectedBit->bit);
                        root_edges[inner].push_back(selectedBit->bit);
                    }
                }
                if (outer.empty() && !selectedBit && port.direction == slang::ast::ArgumentDirection::In &&
                    port.getType().getBitWidth() == 1) {
                    auto invertedSource = oneBitInversionSource(*expr, parent_path);
                    if (!invertedSource.empty())
                        resetInversions[std::move(invertedSource)].push_back(inner);
                }
                if (auto mux = resetMuxInputs.find(path + ".clk_o");
                    mux != resetMuxInputs.end() && port.direction == slang::ast::ArgumentDirection::In) {
                    const auto source = !outer.empty() ? outer : selectedBit ? selectedBit->bit : std::string{};
                    const auto dependencies =
                        source.empty() ? expressionDependencies(*expr, parent_path) : std::vector<std::string>{};
                    if (port.name == "clk0_i") {
                        mux->second.input0_source = source;
                        mux->second.input0_dependencies = dependencies;
                    } else if (port.name == "clk1_i") {
                        mux->second.input1_source = source;
                        mux->second.input1_dependencies = dependencies;
                    } else if (port.name == "sel_i") {
                        mux->second.select_source = source;
                        mux->second.select_dependencies = dependencies;
                        const auto* cached = expr->getConstant();
                        if (cached && *cached && cached->isInteger() && !cached->hasUnknown()) {
                            mux->second.selected_input = cached->isTrue();
                        } else if (!cached) {
                            slang::ast::EvalContext context(*inst);
                            const auto value = expr->eval(context);
                            if (value && value.isInteger() && !value.hasUnknown())
                                mux->second.selected_input = value.isTrue();
                        }
                    }
                }
                if (port.direction == slang::ast::ArgumentDirection::InOut ||
                    (outer.empty() && !selectedBit && port.direction == slang::ast::ArgumentDirection::Out))
                    opaque(*expr, parent_path);
                if (outer.empty())
                    continue;
                auto link = [&](const std::string& suffix, bool indexedResetField = false) {
                    if (port.direction == slang::ast::ArgumentDirection::In) {
                        addAlias(outer + suffix, inner + suffix);
                        if (indexedResetField)
                            resetIndexedFieldAliases[outer + suffix].push_back(inner + suffix);
                    } else if (port.direction == slang::ast::ArgumentDirection::Out) {
                        addAlias(inner + suffix, outer + suffix);
                        // A bundle can export one internal clock on multiple
                        // fields. Stop at the individual cell driving it.
                        if (suffix.empty())
                            outputNets.insert(outer);
                        if (indexedResetField)
                            resetIndexedFieldAliases[inner + suffix].push_back(outer + suffix);
                    }
                };

                auto linkField = [&](const slang::ast::Symbol& field) {
                    if (field.kind != slang::ast::SymbolKind::Field)
                        return;
                    const std::string fieldName(field.name);
                    const bool resetField = isResetName(fieldName);
                    if (!resetField && !isClockName(fieldName))
                        return;
                    const auto& fieldType = field.as<slang::ast::FieldSymbol>().getType();
                    const bool indexedResetField = resetField && fieldType.isIntegral() && fieldType.hasFixedRange() &&
                                                   fieldType.getBitWidth() > 1 &&
                                                   fieldType.getFixedRange().fullWidth() == fieldType.getBitWidth();
                    link("." + fieldName, indexedResetField);
                };

                const auto& type = port.getType().getCanonicalType();
                if (type.kind == slang::ast::SymbolKind::PackedStructType) {
                    for (const auto& field : type.as<slang::ast::PackedStructType>().members())
                        linkField(field);
                } else if (type.kind == slang::ast::SymbolKind::UnpackedStructType) {
                    for (const auto& field : type.as<slang::ast::UnpackedStructType>().members())
                        linkField(field);
                } else {
                    link("");
                }
            }
        }

        for (const auto& member : instanceMembers(scope)) {
            if (member.kind == slang::ast::SymbolKind::ContinuousAssign) {
                const auto& assign = member.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
                if (assign.kind != slang::ast::ExpressionKind::Assignment)
                    continue;
                const auto& expr = assign.as<slang::ast::AssignmentExpression>();
                const auto lhs = clockPath(expr.left(), path);
                if (lhs.empty())
                    opaque(expr.left(), path);
                recordDriver(lhs, *expr.left().type, expr.right(), path);
                recordResetInversion(expr, path);
            } else if (member.kind == slang::ast::SymbolKind::NetAlias) {
                for (const auto* pin : member.as<slang::ast::NetAliasSymbol>().getNetReferences())
                    opaque(*pin, path);
            } else if (member.kind == slang::ast::SymbolKind::PrimitiveInstance) {
                const auto& gate = member.as<slang::ast::PrimitiveInstanceSymbol>();
                for (const auto* pin : primitiveOutputs(gate)) {
                    if (!pin)
                        continue;
                    const auto output = clockPath(*pin, path);
                    if (isParityGate(gate) && !output.empty())
                        branches.driver(output, {});
                    else
                        opaque(*pin, path);
                }
            } else if (member.kind == slang::ast::SymbolKind::Net) {
                const auto& net = member.as<slang::ast::NetSymbol>();
                if (const auto* value = net.getInitializer()) {
                    const auto lhs = net.getHierarchicalPath();
                    recordDriver(lhs, net.getType(), *value, path);
                    if (net.getType().getBitWidth() == 1) {
                        auto source = oneBitInversionSource(*value, path);
                        if (!source.empty())
                            resetInversions[std::move(source)].push_back(lhs);
                    }
                }
            } else if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
                const auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
                if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysFF ||
                    block.procedureKind == slang::ast::ProceduralBlockKind::Always) {
                    using namespace slang::ast;
                    const auto* timed = block.getBody().as_if<TimedStatement>();
                    if (!timed)
                        continue;
                    if (const auto* target = recordToggle(*timed, toggles))
                        clockWriters.push_back({clockPath(*target), target, &block});
                    auto event = [&](const TimingControl& control) {
                        const auto* signal = control.as_if<SignalEventControl>();
                        if (!signal || clockEvent(*signal).edge == EdgeKind::None)
                            return;
                        bool inverted = false;
                        const Scope* home = &scope;
                        const auto& clock = eventSignal(clockEvent(*signal, &home).expr, inverted, &home);
                        auto name = eventLogic(clock, *home);
                        if (name.empty())
                            name = clockPath(clock, path);
                        else if (computedClocks.insert(name).second)
                            recordDriver(name, *clock.type, clock, path);
                        if ((clockEvent(*signal).edge == EdgeKind::NegEdge) != inverted)
                            fallingEvents.insert(name);
                        (block.procedureKind == ProceduralBlockKind::AlwaysFF ? usedClocks : plainEvents)
                            .insert(std::move(name));
                    };
                    if (const auto* list = timed->timing.as_if<EventListControl>()) {
                        for (const auto* item : list->events)
                            if (item)
                                event(*item);
                    } else
                        event(timed->timing);
                }
                if (const auto latch = latchOf(block); branches.latch(latch, path))
                    clockWriters.push_back({clockPath(*latch.target, path), latch.target, &block});
                if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysComb) {
                    if (const auto* assignment = soleUnconditionalAssignment(block.getBody()))
                        recordResetInversion(*assignment, path);
                }
            } else if (member.kind == slang::ast::SymbolKind::Instance) {
                const auto& child = member.as<slang::ast::InstanceSymbol>();
                self(self, child.body, path + "." + instanceName(child), path, &child);
            } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
                const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
                if (block.isUninstantiated)
                    continue;
                const std::string name = block.getExternalName();
                self(self, block, name.empty() ? path : path + "." + name, path, nullptr);
            } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
                const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
                for (const auto* entry : array.entries) {
                    if (!entry || entry->isUninstantiated)
                        continue;
                    self(self, *entry, path + "." + generateBlockName(*entry), path, nullptr);
                }
            }
        }
    };

    auto& root = compilation_.getRoot();
    std::unordered_map<std::string, std::unordered_set<ClockSource*>> candidates;
    std::unordered_set<std::string> declared;
    std::deque<std::pair<std::string, ClockSource*>> pending;
    std::vector<std::pair<std::string, ClockSource*>> seeds;
    for (auto* top : root.topInstances)
        if (top)
            visitScope(visitScope, top->body, std::string(top->name), "", top);
    clock_db_.written_twice = writtenTwice(root, clockWriters);
    for (const auto& path : clock_db_.written_twice) {
        toggles.erase(path);
        branches.lowLatches.erase(path);
    }

    // Expand only packed lanes that feed event controls. Keep these edges
    // separate from whole-signal aliases used by reset analysis.
    const auto gateInputs = branches.linkGates();
    case_diagnostics_.clear();
    std::unordered_set<std::string> clockPins;
    for (const auto* top : root.topInstances)
        for (const auto& source : clock_db_.sources)
            if (top && !source->origin_signal.empty())
                clockPins.insert(scopedClockPath(source->origin_signal, std::string(top->name)));
    const auto clockDrivers =
        clock_detail::clockAliases(compilation_, clock_db_, safe_mux_cells_, usedClocks, plainEvents, gateInputs,
                                   clockPins, branches.ambiguousRoutes, sdc_ ? &*sdc_ : nullptr, case_diagnostics_);
    branches.ambiguousRoutes.insert(clockDrivers.ambiguous.begin(), clockDrivers.ambiguous.end());
    for (const auto& [output, input] : clockDrivers.direct) {
        if (auto parent = branches.parents.find(output); parent != branches.parents.end()) {
            if (parent->second.origin == input)
                continue;
        } else
            branches.driver(output, input);
        selectedClockEdges[input].push_back(output);
        root_edges[input].push_back(output);
    }
    // Trace only transparent parents. A like-named event in a sibling is
    // irrelevant, and a clock declared on a pin takes precedence there.
    std::unordered_set<std::string> drivesEvent;
    auto traceEvent = [&](std::string path) {
        while (!path.empty() && drivesEvent.insert(path).second) {
            const auto parent = branches.parents.find(path);
            if (parent == branches.parents.end() || declared.contains(path))
                break;
            path = parent->second.origin;
        }
        return path;
    };
    std::unordered_set<std::string> scalarInputs;
    for (auto* top : root.topInstances) {
        if (!top)
            continue;
        const std::string top_path(top->name);
        std::unordered_set<std::string> top_ports, top_inputs;
        for (const auto& member : top->body.members()) {
            if (member.kind == slang::ast::SymbolKind::Port) {
                top_ports.insert(std::string(member.name));
                const auto& port = member.as<slang::ast::PortSymbol>();
                if (port.direction == slang::ast::ArgumentDirection::In) {
                    top_inputs.insert(std::string(member.name));
                    if (port.getType().isIntegral() && port.getType().getBitWidth() == 1)
                        scalarInputs.insert(top_path + "." + std::string(member.name));
                }
            }
        }
        for (const auto& input : top_inputs)
            branches.origins.insert(top_path + "." + input);
        for (const auto& source : clock_db_.sources) {
            const auto& origin = source->origin_signal;
            if (origin.empty())
                continue;
            const auto path = scopedClockPath(origin, top_path);
            const auto relative = path.substr(top_path.size() + 1);
            // Keep each selected input bit as its own source, including
            // when it reaches an event through a renamed wire or port.
            if (relative.find('.') == std::string::npos &&
                !top_ports.contains(relative.substr(0, relative.find('['))) &&
                source->declaration == ClockSource::Declaration::Inferred)
                continue;
            if (source->type == ClockSource::Type::Generated)
                branches.origins.insert(path);
            if (source->declaration != ClockSource::Declaration::Inferred)
                declared.insert(path);
            seeds.emplace_back(path, source.get());
            if (candidates[path].insert(source.get()).second)
                pending.emplace_back(path, source.get());
        }
        // A nonstandard input or a bit of a packed input may first be
        // identified as a clock at an event. Seed that exact path before
        // following aliases so the input and its copies share a domain.
        std::vector<std::string> eventInputs;
        auto addEventInput = [&](const std::string& from) {
            if (candidates.contains(from) || !from.starts_with(top_path + "."))
                return;
            const auto input = from.substr(top_path.size() + 1);
            if (top_inputs.contains(input.substr(0, input.find_first_of("[."))) && !isResetName(input))
                eventInputs.push_back(from);
        };
        for (const auto& [target, master] : toggles)
            if (master.starts_with(top_path + "."))
                addEventInput(traceEvent(master));
        // The inverted operand can be several wrapper ports away from
        // the top input. These edges were collected only for live events.
        std::unordered_set<std::string> phaseInputs;
        for (const auto& [output, input] : clockDrivers.inverted) {
            auto path = input;
            while (phaseInputs.insert(path).second && !declared.contains(path)) {
                const auto it = clockDrivers.direct.find(path);
                if (it == clockDrivers.direct.end()) {
                    addEventInput(path);
                    break;
                }
                path = it->second;
            }
        }
        for (const auto* graph : {&aliases, &selectedClockEdges}) {
            for (const auto& [from, targets] : *graph) {
                auto drivesClock = [&](const auto& signal) { return usedClocks.contains(signal); };
                if (drivesClock(from) || std::ranges::any_of(targets, drivesClock))
                    addEventInput(from);
            }
        }
        std::sort(eventInputs.begin(), eventInputs.end());
        eventInputs.erase(std::unique(eventInputs.begin(), eventInputs.end()), eventInputs.end());
        for (const auto& from : eventInputs) {
            auto source = std::make_unique<ClockSource>();
            source->id = "auto_port_" + from;
            source->name = from.substr(top_path.size() + 1);
            source->type = ClockSource::Type::AutoDetected;
            source->origin_signal = from;
            auto* clock = clock_db_.addSource(std::move(source));
            seeds.emplace_back(from, clock);
            candidates[from].insert(clock);
            pending.emplace_back(from, clock);
        }
    }

    // Distribute a divider from the toggle register through the same
    // aliases as primary clocks, including packed selects and child ports.
    if (!toggles.empty())
        for (const auto* events : {&usedClocks, &plainEvents})
            for (const auto& path : *events)
                traceEvent(path);
    std::vector<std::pair<ClockSource*, std::string>> dividers;
    for (const auto& [path, master] : toggles) {
        auto name = path.substr(path.rfind('.') + 1);
        if (master.empty() || declared.contains(path) || (!drivesEvent.contains(path) && !isClockName(name)))
            continue;
        ClockSource* clock = nullptr;
        if (auto found = candidates.find(path); found != candidates.end()) {
            if (found->second.size() != 1)
                continue;
            clock = *found->second.begin();
        } else {
            auto source = std::make_unique<ClockSource>();
            source->id = "divider_" + path;
            source->name = name;
            source->origin_signal = path;
            clock = clock_db_.addSource(std::move(source));
            candidates[path].insert(clock);
            pending.emplace_back(path, clock);
            seeds.emplace_back(path, clock);
        }
        branches.origins.insert(path);
        clock->type = ClockSource::Type::Generated;
        clock->divide_by = 2;
        dividers.emplace_back(clock, master);
    }
    // Clock YAML references source names. Qualify both sides of a collision
    // before making domains so the first visited sibling never wins by luck.
    std::unordered_map<std::string, size_t> names;
    for (const auto& source : clock_db_.sources)
        ++names[source->name];
    for (const auto& [clock, master] : dividers)
        if (names.at(clock->name) > 1)
            clock->name = clock->origin_signal;

    auto propagate = [&] {
        while (!pending.empty()) {
            auto [path, source] = std::move(pending.front());
            pending.pop_front();
            // Selected port edges are clock-transparent but must stay out
            // of the whole-signal aliases used by reset analysis.
            for (const auto* graph : {&aliases, &selectedClockEdges}) {
                auto it = graph->find(path);
                if (it == graph->end())
                    continue;
                for (const auto& next : it->second) {
                    // A clock explicitly defined on a pin starts at that pin.
                    if (!declared.contains(next) && !branches.ambiguousRoutes.contains(next) &&
                        candidates[next].insert(source).second)
                        pending.emplace_back(next, source);
                }
            }
        }
    };
    propagate();

    // A mux can expose both polarities of one input. Keep that evidence
    // out of the root graph and reject generated or ambiguous boundaries.
    std::erase_if(clock_db_.phase_paths, [&](const auto& item) {
        const auto& path = item.second.root;
        if (declared.contains(path))
            return !candidates.contains(path) || candidates.at(path).size() != 1 ||
                   (*candidates.at(path).begin())->type != ClockSource::Type::Primary;
        return !scalarInputs.contains(path) || (branches.origins.contains(item.first) && item.first != path);
    });

    // Follow the phase only to a scalar input or explicit primary clock.
    // Keep these paths out of direct aliases, which also propagate resets.
    std::map<std::string, std::pair<std::string, bool>> phases;
    std::unordered_set<std::string> gatedPhases;
    auto tracePhase = [&](const std::string& event) {
        if (candidates.contains(event))
            return;
        std::unordered_set<std::string> seen;
        auto path = event;
        bool inverted = false, changed = false, gated = false;
        while (!branches.ambiguousRoutes.contains(path) && seen.insert(path).second) {
            if (scalarInputs.contains(path) || declared.contains(path)) {
                if (changed && candidates.contains(path) && candidates.at(path).size() == 1 &&
                    (*candidates.at(path).begin())->type != ClockSource::Type::Generated) {
                    // Only the root crosses a gate. Its input may never be
                    // sampled directly and must not create a clock domain.
                    if (gated) {
                        root_edges[path].push_back(event);
                        gatedPhases.insert(event);
                    } else
                        phases.emplace(event, std::pair{path, inverted});
                }
                return;
            }
            if (branches.origins.contains(path))
                return;
            if (auto inv = clockDrivers.inverted.find(path); inv != clockDrivers.inverted.end()) {
                path = inv->second;
                inverted = !inverted;
                changed = true;
            } else if (auto gate = gateInputs.find(path); gate != gateInputs.end()) {
                path = gate->second;
                gated = true;
            } else if (auto alias = clockDrivers.direct.find(path); alias != clockDrivers.direct.end())
                path = alias->second;
            else
                return;
        }
    };
    if (!clockDrivers.inverted.empty())
        for (const auto* events : {&usedClocks, &plainEvents})
            for (const auto& event : *events)
                tracePhase(event);

    // A computed clock can feed several wrappers before reaching any FF.
    // Find the common wire before the instance walk can create one clock
    // per wrapper. Stop at an opaque driver, never cross a gate or mux.
    std::map<std::string, size_t> consumers;
    auto sharedOrigin = [&](const std::string& event) {
        if (event.empty() || phases.contains(event) || isResetName(event.substr(event.rfind('.') + 1)))
            return;
        std::unordered_set<std::string> seen;
        auto path = event;
        while (!candidates.contains(path) && seen.insert(path).second) {
            auto it = branches.parents.find(path);
            if (it == branches.parents.end() || it->second.origin.empty() || it->second.gated ||
                outputNets.contains(path)) {
                ++consumers[path];
                return;
            }
            path = it->second.origin;
        }
    };
    for (const auto& event : usedClocks)
        sharedOrigin(event);
    for (const auto& event : plainEvents)
        if (!usedClocks.contains(event))
            sharedOrigin(event);
    // A gated phase needs its own clock before relationship inference,
    // even for a single use of a wire whose name does not resemble a clock.
    for (const auto& event : gatedPhases)
        consumers.try_emplace(event);
    for (const auto& [path, count] : consumers) {
        if (count < 2 && !gatedPhases.contains(path))
            continue;
        auto source = std::make_unique<ClockSource>();
        source->id = "auto_port_" + path;
        source->name = path.substr(path.rfind('.') + 1);
        source->origin_signal = path;
        auto* clock = clock_db_.addSource(std::move(source));
        candidates[path].insert(clock);
        pending.emplace_back(path, clock);
    }
    propagate();

    // A node reachable from more than one physical source is ambiguous, such
    // as a mux output. Leave it unresolved rather than silently choosing one.
    for (const auto& [path, sources] : candidates) {
        if (sources.size() != 1 || clock_db_.net_by_path.contains(path))
            continue;
        auto net = std::make_unique<ClockNet>();
        net->hier_path = path;
        net->source = *sources.begin();
        clock_db_.addNet(std::move(net));
    }

    // Register only a sampled edge. A falling edge after inversion must
    // not introduce an unused opposite-edge domain.
    for (const auto& [event, phase] : phases) {
        if (candidates.contains(event))
            continue;
        // The FF classifier records the effective input path after
        // normalizing a static inversion.
        clock_db_.phase_paths.try_emplace(phase.first, ClockDatabase::PhasePath{phase.first});
        auto net = std::make_unique<ClockNet>();
        net->hier_path = event;
        net->phase_origin = clock_db_.net_by_path.at(phase.first);
        net->source = net->phase_origin->source;
        net->phase_inverted = phase.second;
        if (fallingEvents.contains(event) != net->phase_inverted)
            net->edge = Edge::Negedge;
        clock_db_.addNet(std::move(net));
    }

    // Input pin aliases now resolve, including a generated clock declared
    // before its master. Compute roots only after linking those masters.
    for (const auto& [clock, master] : dividers) {
        const auto net = clock_db_.net_by_path.find(master);
        if (net != clock_db_.net_by_path.end() && net->second->source != clock)
            clock->master = net->second->source;
    }
    resolveSdcMasters();
    std::unordered_map<std::string, std::unordered_set<ClockSource*>> roots;
    pending.clear();
    for (const auto& [path, source] : seeds) {
        auto* root_source = rootSource(source);
        if (!root_source)
            continue;
        if (roots[path].insert(root_source).second)
            pending.emplace_back(path, root_source);
    }
    while (!pending.empty()) {
        auto [path, source] = std::move(pending.front());
        pending.pop_front();
        auto it = root_edges.find(path);
        if (it == root_edges.end())
            continue;
        for (const auto& next : it->second) {
            // An explicit clock starts a new root here. Generated clocks
            // already seed their own resolved master above.
            if (!declared.contains(next) && !branches.ambiguousRoutes.contains(next) &&
                roots[next].insert(source).second)
                pending.emplace_back(next, source);
        }
    }
    for (const auto& [path, sources] : roots) {
        if (sources.size() == 1)
            clock_db_.root_by_path[path] = *sources.begin();
    }
    usedClocks.merge(plainEvents);
    for (const auto& [output, input] : gateInputs)
        usedClocks.insert(output);
    branches.resolve(usedClocks, clock_db_);
    clock_db_.ambiguous_reset_routes = std::move(branches.ambiguousRoutes);
    // Preserve the normal event walk's stop at every generated clock.
    // For FIFO reads only, validate each declared unit copy independently
    // against the RTL path to the very next clock boundary.
    const auto declaredNames = clock_db_.constraintSources();
    auto uniqueClock = [&](const std::string& path, ClockSource* source) {
        const auto it = candidates.find(path);
        const auto name = declaredNames.find(source->name);
        return !source->name.empty() && name != declaredNames.end() && name->second == source &&
               it != candidates.end() && it->second.size() == 1 && it->second.contains(source);
    };
    for (const auto& [path, source] : seeds) {
        if (source->declaration != ClockSource::Declaration::Sdc || !source->master || source->divide_by != 1 ||
            source->multiply_by != 1 || source->invert || source->duty_cycle_specified || !uniqueClock(path, source))
            continue;
        GatePaths::Branch branch{path, false};
        std::unordered_set<std::string> seen;
        while (seen.insert(branch.origin).second) {
            const auto parent = branches.parents.find(branch.origin);
            if (parent == branches.parents.end() || parent->second.origin.empty())
                break;
            branch.gated |= parent->second.gated;
            branch.origin = parent->second.origin;
            if (branches.origins.contains(branch.origin) || declared.contains(branch.origin)) {
                if (uniqueClock(branch.origin, source->master))
                    clock_db_.verified_gate_masters.emplace(path, branch);
                break;
            }
        }
    }
    clock_db_.directed_aliases = std::move(aliases);
    clock_db_.reset_inversions = std::move(resetInversions);
    clock_db_.reset_selected_aliases = std::move(resetSelectedAliases);
    clock_db_.reset_indexed_field_aliases = std::move(resetIndexedFieldAliases);
    clock_db_.reset_mux_inputs = std::move(resetMuxInputs);

    // Follow only transparent connections. Ports below the top may use
    // different names, and an inverter changes the local asserted level.
    if (sdc_)
        clock_db_.sgdc_reset_synchronizers = sdc_->reset_synchronizers;
    if (sdc_ && !sdc_->resets.empty()) {
        std::vector<std::string> pending;
        for (const auto& reset : sdc_->resets) {
            clock_db_.sgdc_resets.emplace(reset.path, reset.high);
            clock_db_.sgdc_reset_sync.emplace(reset.path, reset.synchronous);
            if (!reset.synchronous && !clock_db_.ambiguous_reset_routes.contains(reset.path)) {
                clock_db_.sgdc_reset_pins.emplace(reset.path, SignalLevel{reset.path, reset.high});
                pending.push_back(reset.path);
            }
        }
        // A second declaration on a transparent descendant should not
        // interrupt root provenance. Resolve it after propagation so the
        // result is independent of the order of the SGDC lines.
        std::unordered_map<std::string, std::string> upstream;
        while (!pending.empty()) {
            auto pin = std::move(pending.back());
            pending.pop_back();
            const auto& origin = clock_db_.sgdc_reset_pins.at(pin);
            auto follow = [&](const auto& aliases, bool invert, bool selected = false) {
                const auto it = aliases.find(pin);
                if (it == aliases.end())
                    return;
                for (const auto& dest : it->second) {
                    if (clock_db_.ambiguous_reset_routes.contains(dest))
                        continue;
                    // The selected-bit table also indexes aggregate FF candidates.
                    // Only the exact physical driver can propagate a reset.
                    if (selected) {
                        const auto driver = branches.parents.find(dest);
                        if (driver == branches.parents.end() || driver->second.origin != pin || driver->second.gated)
                            continue;
                    }
                    const bool high = origin.high != invert;
                    const auto [alias, added] =
                        clock_db_.sgdc_reset_pins.try_emplace(dest, SignalLevel{origin.path, high});
                    if (added)
                        pending.push_back(dest);
                    else if (alias->second.path == dest && alias->second.high == high && origin.path != dest)
                        upstream.emplace(dest, origin.path);
                }
            };
            follow(clock_db_.directed_aliases, false);
            follow(clock_db_.reset_inversions, true);
            follow(clock_db_.reset_selected_aliases, false, true);
        }
        if (!upstream.empty()) {
            for (auto& [path, pin] : clock_db_.sgdc_reset_pins) {
                auto root = upstream.find(pin.path);
                if (root == upstream.end())
                    continue;
                const auto& parent = pin.path == path ? root->second : pin.path;
                for (size_t hops = 0; hops < upstream.size(); ++hops) {
                    const auto next = upstream.find(root->second);
                    if (next == upstream.end()) {
                        clock_db_.sgdc_reset_parent.emplace(path, parent);
                        pin.path = root->second;
                        break;
                    }
                    root = next;
                }
            }
        }
    }
    if (sdc_)
        for (const auto& qs : sdc_->quasi_statics)
            clock_db_.sgdc_quasi_statics.push_back(qs.signal);
}

void ClockTreeAnalyzer::propagateFromRoot() {
    // Build initial net map from known sources at top level
    std::unordered_map<std::string, ClockNet*> top_nets;
    for (auto& src : clock_db_.sources) {
        auto net = std::make_unique<ClockNet>();
        net->hier_path = src->origin_signal;
        net->source = src.get();
        auto* net_ptr = clock_db_.addNet(std::move(net));
        top_nets[src->origin_signal] = net_ptr;
    }

    for (const auto* top : compilation_.getRoot().topInstances) {
        if (top)
            propagateInstance(*top, top_nets);
    }
}

void ClockTreeAnalyzer::propagateInstance(
    const slang::ast::InstanceSymbol& inst,
    const std::unordered_map<std::string, ClockNet*>& parent_nets,
    const std::string& hier_prefix)
{
    std::string inst_path = hier_prefix.empty() ? instanceName(inst) : hier_prefix + "." + instanceName(inst);
    std::unordered_map<std::string, ClockNet*> local_nets;

    auto port_connections = inst.getPortConnections();

    if (port_connections.empty()) {
        // Root-level instance: no port connections from parent.
        // Seed local_nets directly from parent_nets — the port names at the
        // module boundary correspond to top-level clock source names.
        for (auto& [name, net] : parent_nets) {
            local_nets[name] = net;
        }
    } else {
        // Map port connections: resolve the actual expression to find parent clock net
        const auto parent_dot = inst_path.rfind('.');
        const std::string parent_scope =
            parent_dot == std::string::npos ? std::string{} : inst_path.substr(0, parent_dot);
        for (auto* conn : port_connections) {
            if (!conn) continue;

            auto& port = conn->port;
            std::string port_name(port.name);

            const auto pin = clock_db_.net_by_path.find(inst_path + "." + port_name);
            if (pin != clock_db_.net_by_path.end() &&
                (pin->second->phase_origin || pin->second->source->declaration != ClockSource::Declaration::Inferred)) {
                local_nets[port_name] = pin->second;
                continue;
            }
            ClockNet* parent_clock_net = nullptr;
            SignalRef actual;

            // Resolve the actual signal name from the connection expression
            auto* expr = conn->getExpression();
            if (expr) {
                actual = signalNamedBy(*expr, parent_scope);
                if (auto known = clock_db_.net_by_path.find(actual.path); known != clock_db_.net_by_path.end())
                    parent_clock_net = known->second;
                else if (auto net = parent_nets.find(actual.name); !actual.by_path && net != parent_nets.end())
                    parent_clock_net = net->second;
            }

            // Lazy port-driven clock unification: if the parent
            // expression doesn't have a registered ClockNet but the
            // submodule uses this port in an always_ff sensitivity
            // list, the parent expression IS a clock signal. Auto-
            // register it so the child's FFs share the parent's
            // clock domain. Without this step, parent ports named
            // `cb`, `tck`, `phy_clock`, etc. (which fail the
            // isClockName heuristic) end up as separate domains
            // from the submodule's `clk_i`, creating spurious
            // cross-domain crossings inside what is actually one
            // physical clock.
            if (!parent_clock_net && !actual.name.empty() && isPortUsedAsClock(inst, port_name)) {
                // The path tells apart two physically distinct
                // clocks that happen to share a leaf name in
                // different parent scopes, so that they do NOT
                // merge into one ClockSource.
                ClockSource* src_ptr = nullptr;
                for (auto& s : clock_db_.sources) {
                    if (s->origin_signal == actual.path) {
                        src_ptr = s.get();
                        break;
                    }
                }
                if (!src_ptr) {
                    auto src = std::make_unique<ClockSource>();
                    src->id = "auto_port_" + actual.path;
                    src->name = actual.name; // human-readable leaf
                    src->type = ClockSource::Type::AutoDetected;
                    src->origin_signal = actual.path; // structural identity
                    src_ptr = clock_db_.addSource(std::move(src));
                }
                auto net = std::make_unique<ClockNet>();
                net->hier_path = actual.path;
                net->source = src_ptr;
                parent_clock_net = clock_db_.addNet(std::move(net));
            }

            if (parent_clock_net) {
                // A primary clock declared on a receiving wire must not
                // acquire the driver's upstream root through its output pin.
                const auto* pinPort = port.as_if<slang::ast::PortSymbol>();
                if (pinPort && pinPort->direction == slang::ast::ArgumentDirection::Out &&
                    parent_clock_net->source->type == ClockSource::Type::Primary &&
                    parent_clock_net->source->declaration != ClockSource::Declaration::Inferred)
                    continue;
                auto net = std::make_unique<ClockNet>();
                net->hier_path = inst_path + "." + port_name;
                net->source = parent_clock_net->source; // Same source!
                net->edge = parent_clock_net->edge;
                auto* net_ptr = clock_db_.addNet(std::move(net));
                local_nets[port_name] = net_ptr;
            }
        }
    }

    // Collect clocks from always_ff sensitivity lists in this instance
    collectSensitivityClocks(inst, local_nets, inst_path);

    // Recurse into children: regular module instances AND generate
    // blocks. Generate blocks are part of the enclosing module's scope,
    // so they share `local_nets` and any module instance inside them
    // must inherit the parent's clock connections (Finding 4 fix).
    propagateChildren(inst.body, local_nets, inst_path);
}

void ClockTreeAnalyzer::propagateChildren(
    const slang::ast::Scope& scope,
    const std::unordered_map<std::string, ClockNet*>& local_nets,
    const std::string& inst_path)
{
    for (auto& member : instanceMembers(scope)) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            auto& child = member.as<slang::ast::InstanceSymbol>();
            propagateInstance(child, local_nets, inst_path);
            continue;
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated) continue;
            std::string gen_name = gen.getExternalName();
            std::string gen_path = inst_path;
            if (!gen_name.empty())
                gen_path = inst_path + "." + gen_name;
            propagateChildren(gen, local_nets, gen_path);
            continue;
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (!entry || entry->isUninstantiated) continue;
                std::string entry_path = inst_path + "." + generateBlockName(*entry);
                propagateChildren(*entry, local_nets, entry_path);
            }
        }
    }
}

void ClockTreeAnalyzer::collectSensitivityClocks(
    const slang::ast::InstanceSymbol& inst,
    std::unordered_map<std::string, ClockNet*>& local_nets,
    const std::string& inst_path)
{
    for (auto& member : inst.body.members()) {
        if (member.kind != slang::ast::SymbolKind::ProceduralBlock)
            continue;

        auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
        if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
            block.procedureKind != slang::ast::ProceduralBlockKind::Always)
            continue;

        auto& body = block.getBody();
        if (body.kind != slang::ast::StatementKind::Timed)
            continue;

        auto& timed = body.as<slang::ast::TimedStatement>();
        auto& timing = timed.timing;

        // Extract events from sensitivity list
        std::vector<std::pair<SignalRef, Edge>> events;

        auto processEvent = [&](const slang::ast::TimingControl& tc) {
            if (tc.kind != slang::ast::TimingControlKind::SignalEvent)
                return;
            auto& sec = clockEvent(tc.as<slang::ast::SignalEventControl>());
            bool inverted = false;
            const auto& clock = eventSignal(sec.expr, inverted);
            auto signal = signalNamedBy(clock, inst_path, isOutside(clock, inst.body));
            if (signal.name.empty())
                return;
            Edge edge = (sec.edge == slang::ast::EdgeKind::PosEdge) != inverted ? Edge::Posedge : Edge::Negedge;
            events.push_back({std::move(signal), edge});
        };

        if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
            processEvent(timing);
        } else if (timing.kind == slang::ast::TimingControlKind::EventList) {
            auto& list = timing.as<slang::ast::EventListControl>();
            for (auto* ev : list.events) {
                if (ev) processEvent(*ev);
            }
        }

        // Classify: find the clock signal (not a reset)
        for (auto& [signal, edge] : events) {
            const auto& sig_name = signal.name;
            const auto& origin = signal.path;
            const auto& key = signal.by_path ? origin : sig_name;
            bool looks_clock = isClockName(sig_name);
            bool looks_reset = isResetName(sig_name);

            // Skip resets
            if (looks_reset && !looks_clock)
                continue;

            // If this signal is already a known local net, skip
            if (local_nets.count(key))
                continue;
            if (auto known = clock_db_.net_by_path.find(origin); known != clock_db_.net_by_path.end()) {
                local_nets[key] = known->second;
                continue;
            }

            // A computed local clock belongs to its declaration. Merging
            // equal leaf names here can hide crossings between two cells.
            ClockSource* found_source = nullptr;
            for (auto& src : clock_db_.sources) {
                if (src->origin_signal == origin) {
                    found_source = src.get();
                    break;
                }
            }

            // If no source found and it looks like a clock, create auto-detected
            if (!found_source && looks_clock) {
                auto src = std::make_unique<ClockSource>();
                src->id = "auto_sens_" + origin;
                src->name = sig_name;
                src->type = ClockSource::Type::AutoDetected;
                src->origin_signal = origin;
                found_source = clock_db_.addSource(std::move(src));
            }

            if (found_source) {
                auto net = std::make_unique<ClockNet>();
                net->hier_path = origin;
                net->source = found_source;
                net->edge = edge;
                auto* net_ptr = clock_db_.addNet(std::move(net));
                local_nets[key] = net_ptr;
            }
        }
    }
}

// ── Phase 1b+: PLL/MMCM detection ──

static bool isPLLName(const std::string& name) {
    std::string upper = name;
    std::transform(upper.begin(), upper.end(), upper.begin(),
        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    for (auto& pat : {"PLL", "MMCM", "DCM", "CLKGEN"}) {
        if (upper.find(pat) != std::string::npos) return true;
    }
    return false;
}

void ClockTreeAnalyzer::detectPLLOutputs() {
    for (const auto* top : compilation_.getRoot().topInstances) {
        if (top)
            detectPLLOutputsInInstance(*top, std::string(top->name));
    }
}

void ClockTreeAnalyzer::detectPLLOutputsInInstance(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path)
{
    for (auto& member : instanceMembers(inst.body)) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& child = member.as<slang::ast::InstanceSymbol>();
        std::string child_path = inst_path + "." + instanceName(child);

        auto& def = child.getDefinition();
        std::string def_name(def.name);

        if (isPLLName(def_name)) {
            // Treat output ports of PLL/MMCM instances as primary clock sources
            for (auto& port_member : child.body.members()) {
                if (port_member.kind != slang::ast::SymbolKind::Port) continue;
                auto& port = port_member.as<slang::ast::PortSymbol>();
                if (port.direction != slang::ast::ArgumentDirection::Out) continue;

                std::string port_name(port.name);
                std::string origin = child_path + "." + port_name;

                // Check if already defined
                bool already_exists = false;
                for (auto& src : clock_db_.sources) {
                    if (src->origin_signal == origin || src->name == port_name) {
                        already_exists = true;
                        break;
                    }
                }
                if (already_exists) continue;

                auto src = std::make_unique<ClockSource>();
                src->id = "pll_" + child_path + "_" + port_name;
                src->name = port_name;
                src->type = ClockSource::Type::Primary;
                src->origin_signal = origin;
                clock_db_.addSource(std::move(src));

                // Create a ClockNet for this output
                auto net = std::make_unique<ClockNet>();
                net->hier_path = origin;
                net->source = clock_db_.sources.back().get();
                clock_db_.addNet(std::move(net));
            }
        }

        // Recurse into children
        detectPLLOutputsInInstance(child, child_path);
    }
}

// ── Phase 1b+: Clock gate (ICG) detection ──

// Forward declaration — defined in Helpers section below
static bool matchWordBoundary(const std::string& lower, const char* pattern);

static bool isICGName(const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    // Specific patterns — word-boundary matching to avoid false positives
    for (auto& pat : {"icg", "clkgate", "clock_gate", "clk_gate"}) {
        if (matchWordBoundary(lower, pat)) return true;
    }
    // "cg" only as standalone word boundary (not substring of codec_gen, cfg, etc.)
    if (matchWordBoundary(lower, "cg")) return true;
    return false;
}

void ClockTreeAnalyzer::detectClockGates() {
    for (const auto* top : compilation_.getRoot().topInstances) {
        if (top)
            detectClockGatesInInstance(*top, std::string(top->name));
    }
}

void ClockTreeAnalyzer::detectClockGatesInInstance(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path)
{
    for (auto& member : instanceMembers(inst.body)) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& child = member.as<slang::ast::InstanceSymbol>();
        std::string child_path = inst_path + "." + instanceName(child);

        // Check definition name for ICG patterns
        auto& def = child.getDefinition();
        std::string def_name(def.name);

        if (isICGName(def_name)) {
            // Find the clock output port and mark its net as gated
            std::string enable_signal;
            SignalRef clock_out;

            for (auto* conn : child.getPortConnections()) {
                if (!conn) continue;
                std::string port_name(conn->port.name);
                std::string lower_port = port_name;
                std::transform(lower_port.begin(), lower_port.end(),
                               lower_port.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

                auto* expr = conn->getExpression();
                SignalRef actual;
                if (expr)
                    actual = signalNamedBy(*expr, inst_path);

                if (lower_port.find("en") != std::string::npos && !actual.name.empty())
                    enable_signal = actual.name;
                if ((lower_port.find("clk") != std::string::npos || lower_port.find("ck") != std::string::npos) &&
                    lower_port.find("out") != std::string::npos && !actual.name.empty())
                    clock_out = actual;
                // Also match Q or GCLK output patterns
                if ((lower_port == "q" || lower_port == "gclk" || lower_port == "clk_out" || lower_port == "eclk") &&
                    !actual.name.empty())
                    clock_out = actual;
            }

            // Mark the exact output net as gated. A substring search would
            // mark unrelated sibling clocks with the same leaf name.
            if (!clock_out.name.empty()) {
                const auto& output_path = clock_out.path;
                if (auto existing = clock_db_.net_by_path.find(output_path); existing != clock_db_.net_by_path.end()) {
                    existing->second->is_gated = true;
                    existing->second->gate_enable = enable_signal;
                    detectClockGatesInInstance(child, child_path);
                    continue;
                }
                // No explicit generated-clock net was found for this output.
                auto net = std::make_unique<ClockNet>();
                net->hier_path = output_path;
                // A cell name cannot prove that its output is the input clock.
                // Keep it distinct until the crossing has a verified gate path.
                auto clock = std::make_unique<ClockSource>();
                clock->id = "auto_gate_" + output_path;
                clock->name = clock_out.name;
                clock->origin_signal = output_path;
                net->source = clock_db_.addSource(std::move(clock));
                net->is_gated = true;
                net->gate_enable = enable_signal;
                clock_db_.addNet(std::move(net));
            }
        }

        // Recurse
        detectClockGatesInInstance(child, child_path);
    }
}

// ── Phase 1c: Relationship registration ──

void ClockTreeAnalyzer::importSdcRelationships() {
    const auto names = clock_db_.constraintSources();
    auto descendsFrom = [](ClockSource* source, ClockSource* ancestor) {
        std::unordered_set<ClockSource*> seen;
        bool foundAncestor = false;
        for (auto* master = source->master; master; master = master->master) {
            if (!seen.insert(master).second)
                return false;
            if (master == ancestor)
                foundAncestor = true;
        }
        return foundAncestor;
    };

    for (const auto& group : sdc_->clock_groups) {
        DomainRelationship::Type rel_type;
        switch (group.type) {
            case SdcClockGroup::Type::Asynchronous:
                rel_type = DomainRelationship::Type::Asynchronous; break;
            case SdcClockGroup::Type::Exclusive:
                rel_type = DomainRelationship::Type::PhysicallyExclusive; break;
            case SdcClockGroup::Type::LogicallyExclusive:
                rel_type = DomainRelationship::Type::LogicallyExclusive; break;
        }

        // Resolve each declared clock once and expand only proven master
        // chains. Missing or duplicate names and overlapping clock groups
        // must not create a partially guessed relationship.
        std::vector<std::unordered_set<ClockSource*>> sourceGroups;
        std::unordered_set<ClockSource*> assigned;
        bool valid = true;
        for (size_t i = 0; i < group.groups.size(); ++i) {
            std::unordered_set<ClockSource*> members;
            for (const auto& name : group.groups[i]) {
                const auto match = names.find(name);
                auto* root = match == names.end() ? nullptr : match->second;
                if (!root || (sdc_->sgdc && root->declaration != ClockSource::Declaration::Sgdc)) {
                    valid = false;
                    break;
                }
                members.insert(root);
                if (i < group.include_generated.size() && group.include_generated[i]) {
                    for (const auto& source : clock_db_.sources) {
                        if (source->type == ClockSource::Type::Generated && descendsFrom(source.get(), root))
                            members.insert(source.get());
                    }
                }
            }
            if (!valid || members.empty())
                break;
            for (auto* source : members)
                if (!assigned.insert(source).second)
                    valid = false;
            sourceGroups.push_back(std::move(members));
            if (!valid)
                break;
        }
        if (!valid || sourceGroups.empty()) {
            ++skipped_sdc_relationship_groups_;
            continue;
        }

        // A single explicit group is exclusive/asynchronous to every clock
        // not selected into that group, including generated clocks unless
        // -include_generated_clocks selected them above.
        if (sourceGroups.size() == 1) {
            std::unordered_set<ClockSource*> other;
            for (const auto& source : clock_db_.sources)
                if (!assigned.contains(source.get()))
                    other.insert(source.get());
            if (!other.empty())
                sourceGroups.push_back(std::move(other));
        }

        for (size_t i = 0; i < sourceGroups.size(); ++i) {
            for (size_t j = i + 1; j < sourceGroups.size(); ++j) {
                for (auto* sourceA : sourceGroups[i]) {
                    for (auto* sourceB : sourceGroups[j])
                        clock_db_.relationships.push_back({sourceA, sourceB, rel_type, /*sdc_declared=*/true});
                }
            }
        }
    }
}

void ClockTreeAnalyzer::inferRelationships() {
    // Structural root of a source, mirroring the report's root-domain
    // fields: the unique root reached through root_by_path from the
    // source's origin or any of its nets, the source itself when it is
    // a known root, or its declared master chain.  Ambiguous roots
    // (nets resolving to different roots, e.g. a module named
    // prim_clock_div whose output toggles on another clock) resolve
    // to nullptr and prove nothing.
    std::unordered_set<ClockSource*> knownRoots;
    for (const auto& [path, root] : clock_db_.root_by_path)
        knownRoots.insert(root);
    std::unordered_map<ClockSource*, ClockSource*> structuralRoot;
    for (const auto& source : clock_db_.sources) {
        ClockSource* root = nullptr;
        bool ambiguous = false;
        auto consider = [&](ClockSource* candidate) {
            if (!candidate)
                return;
            if (root && root != candidate)
                ambiguous = true;
            root = candidate;
        };
        if (const auto it = clock_db_.root_by_path.find(source->origin_signal); it != clock_db_.root_by_path.end())
            consider(it->second);
        for (const auto& net : clock_db_.nets) {
            if (net->source != source.get())
                continue;
            if (const auto it = clock_db_.root_by_path.find(net->hier_path); it != clock_db_.root_by_path.end())
                consider(it->second);
        }
        if (!root && knownRoots.contains(source.get()))
            root = source.get();
        if (!root)
            root = rootSource(source.get());
        structuralRoot[source.get()] = ambiguous ? nullptr : root;
    }

    // For sources sharing a master or a unique structural root (a
    // divider/gate tree under one top clock, e.g. clkmgr's
    // clk_io_div4_peri and clk_io_peri under clk_io_i): mark as
    // Divided.  That asserts only that the clocks are harmonically
    // related, not that a capture between them is safe: coincident
    // launch/capture edges still need phase and setup/hold review,
    // which is what the divided CAUTION asks for.  Explicit SDC/YAML
    // relationships (including asynchronous groups) are already
    // registered and win over this inference.
    // For unrelated auto-detected sources: conservatively mark as Asynchronous
    for (size_t i = 0; i < clock_db_.sources.size(); i++) {
        for (size_t j = i + 1; j < clock_db_.sources.size(); j++) {
            auto* a = clock_db_.sources[i].get();
            auto* b = clock_db_.sources[j].get();

            // Skip if relationship already defined (e.g., from SDC)
            bool already_defined = false;
            for (auto& rel : clock_db_.relationships) {
                if ((rel.a == a && rel.b == b) || (rel.a == b && rel.b == a)) {
                    already_defined = true;
                    break;
                }
            }
            if (already_defined) continue;

            if (!a->sgdc_domain.empty() && a->sgdc_domain == b->sgdc_domain) {
                clock_db_.relationships.push_back({a, b, DomainRelationship::Type::SameSource});
                continue;
            }
            // Check if they share a common root source.  A declared
            // master chain keeps its existing (non-inferred) record;
            // a purely structural root is inferred, so an explicit
            // relationship would still take precedence in
            // relationshipBetween.  An unsafe combinational clock
            // proves no harmonic relationship.
            auto* masterRootA = rootSource(a);
            auto* masterRootB = rootSource(b);
            auto* rootA = structuralRoot[a];
            auto* rootB = structuralRoot[b];

            if (masterRootA && masterRootA == masterRootB && (a->master || b->master)) {
                clock_db_.relationships.push_back({a, b, DomainRelationship::Type::Divided});
            } else if (rootA && rootA == rootB && !a->is_unsafe_comb_clock && !b->is_unsafe_comb_clock) {
                // Same structural root → divided/related
                clock_db_.relationships.push_back({a, b, DomainRelationship::Type::Divided, false, true});
            } else {
                // Different root sources → assume async
                clock_db_.relationships.push_back({a, b, DomainRelationship::Type::Asynchronous, false, true});
            }
        }
    }
}

// ── Helpers ──

// Check for pattern at word boundaries (start-of-string or '_', end-of-string or '_')
static bool matchWordBoundary(const std::string& lower, const char* pattern) {
    size_t plen = std::strlen(pattern);
    auto pos = lower.find(pattern);
    while (pos != std::string::npos) {
        size_t end = pos + plen;
        bool start_ok = (pos == 0 || lower[pos - 1] == '_');
        bool end_ok = (end == lower.size() || lower[end] == '_');
        if (start_ok && end_ok) return true;
        pos = lower.find(pattern, pos + 1);
    }
    return false;
}

// Recursively scan a scope (instance body, generate block, generate
// block array entry) for any AlwaysFF block whose sensitivity list
// references `port_name` with a clock edge. Used by
// isPortUsedAsClock so that genvar-wrapped synchronizers like
// `for (genvar i...) begin sync_shift u_sync (.clk_i(...)); end`
// still surface their inner clock edge to the parent's port-driven
// unification logic.
static bool scopeUsesPortAsClock(const slang::ast::Scope& scope,
                                 const std::string& port_name) {
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind !=
                slang::ast::ProceduralBlockKind::AlwaysFF)
                continue;
            auto& body = block.getBody();
            if (body.kind != slang::ast::StatementKind::Timed) continue;
            auto& timed = body.as<slang::ast::TimedStatement>();
            auto& timing = timed.timing;
            auto check_event = [&](const slang::ast::TimingControl& tc) -> bool {
                if (tc.kind != slang::ast::TimingControlKind::SignalEvent)
                    return false;
                auto& sec = clockEvent(tc.as<slang::ast::SignalEventControl>());
                bool inverted = false;
                const auto& clock = eventSignal(sec.expr, inverted);
                if (extractSignalNameFromExpr(clock) != port_name || isOutside(clock, scope))
                    return false;
                return sec.edge == slang::ast::EdgeKind::PosEdge ||
                       sec.edge == slang::ast::EdgeKind::NegEdge;
            };
            if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
                if (check_event(timing)) return true;
            } else if (timing.kind ==
                       slang::ast::TimingControlKind::EventList) {
                auto& list = timing.as<slang::ast::EventListControl>();
                for (auto* ev : list.events) {
                    if (ev && check_event(*ev)) return true;
                }
            }
            continue;
        }
        // Recurse into generate blocks (single + array). The
        // canonical pulp/cdc_fifo_gray pattern wraps sync.sv inside
        // a `for (genvar i...) begin : g_sync ... end`.
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated) continue;
            if (scopeUsesPortAsClock(gen, port_name)) return true;
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (!entry || entry->isUninstantiated) continue;
                if (scopeUsesPortAsClock(*entry, port_name)) return true;
            }
        }
    }
    return false;
}

bool ClockTreeAnalyzer::isPortUsedAsClock(
    const slang::ast::InstanceSymbol& inst,
    const std::string& port_name)
{
    // Reject reset-named ports outright. async resets (`negedge
    // rst_n` / `negedge rst_ni`) appear in the sensitivity list
    // exactly the same way clocks do, but they are NOT clocks --
    // treating them as such would auto-register the reset signal
    // as a ClockSource and leak phantom domains.
    if (isResetName(port_name)) return false;
    return scopeUsesPortAsClock(inst.body, port_name);
}

bool ClockTreeAnalyzer::isClockName(const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (auto& pattern : {"clk", "clock", "ck"}) {
        if (matchWordBoundary(lower, pattern)) return true;
    }
    return false;
}

bool ClockTreeAnalyzer::isResetName(const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    // Check longer patterns first to match correctly (rst_n before rst)
    for (auto& pattern : {"reset", "rstn", "rst_n", "rst"}) {
        if (matchWordBoundary(lower, pattern)) return true;
    }
    return false;
}

} // namespace sv_cdccheck
