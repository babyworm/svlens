#pragma once

#include "sv-cdccheck/types.h"

#include <map>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sv_cdccheck {

// Presentation only. The summary's representative destination may be a
// synchronized branch, so match each open violation against the full path.
struct PortInputGroups {
    std::unordered_map<const CrossingReport*, std::vector<const CrossingReport*>> branches;
    std::unordered_set<const CrossingReport*> nested;

    explicit PortInputGroups(const AnalysisResult& result, bool enabled = true) {
        if (!enabled)
            return;
        using Endpoint = std::pair<std::string_view, std::string_view>;
        std::map<Endpoint, const CrossingReport*> byEndpoint;
        for (const auto& c : result.crossings) {
            if (c.category != ViolationCategory::Caution || c.rule != "Port_input")
                continue;
            for (const auto& receiver : c.path) {
                auto [it, inserted] = byEndpoint.emplace(Endpoint{c.source_signal, receiver}, &c);
                if (!inserted)
                    it->second = nullptr; // Ambiguous summaries stay separate.
            }
        }
        if (byEndpoint.empty())
            return;
        for (const auto& c : result.crossings) {
            if (c.category != ViolationCategory::Violation || c.rule != "Port_unsync")
                continue;
            const auto parent = byEndpoint.find({c.source_signal, c.dest_signal});
            if (parent != byEndpoint.end() && parent->second) {
                branches[parent->second].push_back(&c);
                nested.insert(&c);
            }
        }
    }
};

} // namespace sv_cdccheck
