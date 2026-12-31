#include "hold_waveform.h"
#include "sv-cdccheck/types.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <ostream>
#include <string_view>

namespace sv_cdccheck {

namespace {

// Escaped RTL names can contain VCD keywords and file names can span lines.
std::string clean(std::string text, bool name = false) {
    for (auto& c : text)
        if (c < (name ? '!' : ' ') || c > '~')
            c = '_';
    for (size_t pos = 0; (pos = text.find("$end", pos)) != std::string::npos;)
        text[pos] = '_';
    return text;
}

void declare(std::ostream& out, const char* scope, char id, const std::vector<std::string>& names) {
    if (names.empty())
        return;
    out << "$scope module " << scope << " $end\n";
    for (size_t i = 0; i < names.size(); ++i)
        out << "$var wire 1 " << id << i << " \\" << clean(names[i], true) << " $end\n";
    out << "$upscope $end\n";
}

void update(std::ostream& out, char id, std::string_view before, std::string_view after) {
    for (size_t i = 0; i < after.size(); ++i)
        if (i >= before.size() || before[i] != after[i])
            out << after[i] << id << i << '\n';
}

} // namespace

void HoldWaveform::write(std::ostream& out, const CrossingReport& row, const std::string& source,
                         const std::string& dest) const {
    const auto& hold = *row.hold_check;
    const auto& p = hold.periodic;
    const bool periodic = p && p->waveform.get() == this;
    const auto& trace = periodic ? p->trace : hold.trace;
    out << "$version svlens CDC $end\n$timescale 1 ns $end\n"
        << (periodic ? "$comment Periodic data-hold violation. " : "$comment Data-hold violation. ")
        << "Logical witness only. Step N occurs at tick 10*N. Pulses mark events, not clock levels. $end\n"
        << "$comment " << clean(row.id + " " + row.rule + " " + (periodic ? p->reason : hold.reason)) << " $end\n"
        << "$comment Source " << clean(row.source_signal + " " + source) << " $end\n"
        << "$comment Destination " << clean(row.dest_signal + " " + dest) << " $end\n";
    const auto* divider = periodic ? nullptr : hold.divider_replay.get();
    if (divider)
        out << "$comment parent_edges counts " << divider->parent_event << " " << clean(divider->parent_clock)
            << " events to generate " << divider->generated_event << " " << clean(divider->generated_clock)
            << " at each step, starting from " << clean(divider->reset) << "=" << divider->reset_active << ". $end\n";
    if (divider && divider->release)
        out << "$comment " << clean(divider->release->reg) << " releases after parent edge "
            << divider->release->parent_edge << ". $end\n";
    if (periodic)
        out << "$comment Scheduled edges " << p->edges << " $end\n";
    for (const auto& assumption : periodic ? p->assumptions : hold.assumptions)
        out << "$comment Assumed: " << clean(assumption) << " $end\n";
    for (size_t i = 0; i < trace.size(); ++i)
        out << "$comment Step " << i + 1 << ": " << clean(trace[i]) << " $end\n";

    constexpr std::array events{"source_edge", "dest_edge",      "source_changed",    "late_change",
                                "capture",     "hold_violation", "dest_opposite_edge"};
    const bool opposite = std::ranges::any_of(steps, &Step::opposite_edge);
    const size_t eventCount = opposite ? events.size() : events.size() - 1;
    out << "$scope module hold $end\n$var integer 32 n step $end\n";
    for (size_t i = 0; i < eventCount; ++i)
        out << "$var wire 1 e" << i << " " << events[i] << " $end\n";
    if (divider)
        out << "$var integer 32 c parent_edges $end\n";
    declare(out, "state", 'r', registers);
    declare(out, "inputs", 'p', pins);
    out << "$upscope $end\n$enddefinitions $end\n#0\n$dumpvars\nb0 n\n";
    for (size_t i = 0; i < eventCount; ++i)
        out << "0e" << i << '\n';
    if (divider)
        out << "b0 c\n";
    size_t tick = 0;
    const std::string unknown(pins.size(), 'x');
    update(out, 'p', {}, unknown);
    update(out, 'r', {}, initial);
    out << "$end\n";

    const std::string unobserved(initial.size(), 'x');
    for (size_t i = 0; i < steps.size(); ++i) {
        const auto& s = steps[i];
        const auto time = 10 * (i + 1);
        const bool last = i + 1 == steps.size();
        const std::array active{s.source_edge, s.dest_edge, s.changed,      i + 1 == change_step,
                                last,          last,        s.opposite_edge};
        out << '#' << time - 2 << '\n';
        update(out, 'p', i ? steps[i - 1].after : unknown, s.inputs);
        out << '#' << time << "\nb" << std::bitset<32>(i + 1) << " n\n";
        if (divider) {
            const auto& ticks = divider->ticks;
            const size_t count = tick < ticks.size() && ticks[tick].step == i + 1 ? ticks[tick++].parent_edges : 0;
            out << "b" << std::bitset<32>(count) << " c\n";
        }
        for (size_t j = 0; j < active.size(); ++j)
            if (active[j])
                out << "1e" << j << '\n';
        update(out, 'p', s.inputs, s.after);
        update(out, 'r', i ? steps[i - 1].state : initial, last ? unobserved : s.state);
        out << '#' << time + 5 << '\n';
        for (size_t j = 0; j < active.size(); ++j)
            if (active[j])
                out << "0e" << j << '\n';
    }
    out << '#' << 10 * (steps.size() + 1) << '\n';
}

} // namespace sv_cdccheck
