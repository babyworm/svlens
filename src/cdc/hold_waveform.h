#pragma once

#include <iosfwd>
#include <string>
#include <vector>

namespace sv_cdccheck {

// Each step has post-edge register and sampled input values in the order of the
// labels below. The final capture has no post-edge state in the witness.
struct HoldWaveform {
    struct Step {
        bool source_edge, dest_edge;
        bool changed = false;
        std::string state, inputs, after;
        bool opposite_edge = false;
    };
    std::vector<std::string> registers, pins;
    std::string initial;
    std::vector<Step> steps;
    size_t change_step = 0; // one-based, in the window ending at the failing capture
    std::string file;

    void write(std::ostream& out, const struct CrossingReport& row, const std::string& source,
               const std::string& dest) const;
};

} // namespace sv_cdccheck
