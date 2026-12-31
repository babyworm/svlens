#pragma once

#include "sv-cdccheck/sdc_parser.h"

#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace slang::ast {
class Compilation;
class Expression;
class AssignmentExpression;
class ConditionalStatement;
class ProceduralBlockSymbol;
class Scope;
class SignalEventControl;
class Statement;
class Symbol;
} // namespace slang::ast

namespace sv_cdccheck {

void appendClockRules(slang::ast::Compilation& compilation, const ClockDatabase& db,
                      const std::vector<std::unique_ptr<FFNode>>& nodes, const std::vector<FFEdge>& edges,
                      int requiredStages, std::vector<CrossingReport>& reports,
                      const std::unordered_set<std::string>& safeMuxCells, bool checkClockMux);

// Drops the `Ac_cdc05` clock records of the flops whose clock these rules find free of glitches, such as one
// behind an inverter or a gate with a latch. The default checks do not add the other records of the rules.
void dropSafeClockRecords(slang::ast::Compilation& compilation, const ClockDatabase& db,
                          const std::vector<std::unique_ptr<FFNode>>& nodes, const std::vector<FFEdge>& edges,
                          std::vector<CrossingReport>& reports, const std::unordered_set<std::string>& safeMuxCells);

// The declared path of the net, field or element that `expr` names, as in ClockSource::origin_signal.
std::string eventSignalPath(const slang::ast::Expression& expr);

// Shared with the clock tree walk to preserve generate indices, selected clock
// bits, constant mux arms and casts when tracing a gate back to its enable.
namespace clock_detail {
// Uncheckable selectors cannot establish either a location or a missing SDC target.
struct StaticTarget {
    const slang::ast::Symbol* symbol = nullptr;
    bool uncheckable = false;
};
StaticTarget resolveTarget(std::span<const slang::ast::InstanceSymbol* const> tops, std::string_view target);

struct ClockAliases {
    std::unordered_map<std::string, std::string> direct, inverted;
    std::unordered_set<std::string> ambiguous;
};
ClockAliases clockAliases(slang::ast::Compilation& compilation, ClockDatabase& db,
                          const std::unordered_set<std::string>& safeMuxCells,
                          const std::unordered_set<std::string>& events,
                          const std::unordered_set<std::string>& plainEvents,
                          const std::unordered_map<std::string, std::string>& gates,
                          const std::unordered_set<std::string>& clockPins,
                          const std::unordered_set<std::string>& ambiguous, const SdcConstraints* sdc,
                          std::vector<SdcDiagnostic>& diagnostics);
std::string clockPath(const slang::ast::Expression& expr, const std::string& scope = {});
std::string oneBitInversionSource(const slang::ast::Expression& expr, const std::string& scope = {});
std::vector<std::string> expressionDependencies(const slang::ast::Expression& expr, const std::string& scope = {});
// The event of the clocking block that `event` names, as in `@(cb)`, or else `event` itself. `scope` gets the one
// with that clocking block.
const slang::ast::SignalEventControl& clockEvent(const slang::ast::SignalEventControl& event,
                                                 const slang::ast::Scope** scope = nullptr);
// What a clock event samples, without casts, inversions and logic with constants: `posedge (clk ^ 1'b1)` is
// `negedge clk`. The signal can be `outside` the instance of `scope`, behind a modport or a clocking block.
const slang::ast::Expression& eventSignal(const slang::ast::Expression& expr, bool& inverted,
                                          const slang::ast::Scope** scope = nullptr);
bool isOutside(const slang::ast::Expression& signal, const slang::ast::Scope& scope);
// The name of a clock that its event computes, as in `posedge (clk & en)`. Empty if `clock` is one signal.
std::string eventLogic(const slang::ast::Expression& clock, const slang::ast::Scope& scope);
const slang::ast::AssignmentExpression* soleUnconditionalAssignment(const slang::ast::Statement& stmt);
// A block that is only a latch: an `if` without an `else`, in an always_latch or in an always block without an
// edge. `open` is null for any other block, `target` and `value` unless the latch makes one plain assignment.
struct Latch {
    const slang::ast::Expression* open = nullptr;
    const slang::ast::Expression* target = nullptr;
    const slang::ast::Expression* value = nullptr;
};
Latch latchOf(const slang::ast::ProceduralBlockSymbol& block);
} // namespace clock_detail
} // namespace sv_cdccheck
