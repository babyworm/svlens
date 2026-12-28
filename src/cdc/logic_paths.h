#pragma once

#include <slang/text/SourceLocation.h>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <vector>

namespace sv_cdccheck {

// A projected origin carries one structural witness and an optional fork. Shared inputs can
// append an alias to a whole cone without copying every origin in it.
// Zero is the empty path. A dropped fragment invalidates the whole path.
struct LogicPaths {
    using Id = uint32_t;
    static constexpr Id missing = UINT32_MAX;
    static constexpr Id branch = 1u << 31;

    struct Step {
        std::string name;
        std::string op;
        slang::SourceLocation location;
        bool control;
    };
    struct Fork {
        Id prefix = 0;
        Id replacement = 0;
    };
    struct Routes {
        Id primary = 0;
        Fork fork;
        bool control = false;
        bool mixed = false;
    };
    std::vector<Step> steps;
    std::vector<std::pair<Id, Id>> joins;
    std::set<std::string> incomplete;
    bool limited = false;

    // After a merge every subsequent projection appends the same suffix.
    // Remember the two prefixes once instead of duplicating that suffix.
    Id fork(Id a, Id b) {
        if (!a || !b || a == b || a == missing || b == missing)
            return 0;
        if (forks.size() >= (1u << 22)) {
            limited = true;
            return 0;
        }
        forks.push_back({a, b});
        return Id(forks.size());
    }

    // A primary path may be shared by unrelated FF pairs. Keep each
    // selection on its own edge, including across masked-edge removal.
    void record(Id& handle, Id path, Id split, bool control) {
        if (!path || path == missing)
            return;
        if (!handle) {
            edges.push_back({path, split ? forks[split - 1] : Fork{}, control});
            handle = Id(edges.size());
            return;
        }
        auto& saved = edges[handle - 1];
        if (saved.mixed)
            return;
        // Prefer one data and one control witness over two data arms.
        if (path != saved.primary && (!saved.fork.replacement || control != saved.control)) {
            saved.fork = {saved.primary, path};
            saved.mixed = control != saved.control;
        } else if (split && !saved.fork.replacement)
            saved.fork = forks[split - 1];
    }

    const Routes& routes(Id handle) const { return edges.at(handle - 1); }

    Id step(std::string_view name, std::string_view op, slang::SourceLocation site, bool control) {
        // Different lanes of the same assignment share one displayed hop.
        const auto hash = std::hash<std::string_view>{}(name) ^ std::hash<slang::SourceLocation>{}(site);
        const auto [begin, end] = sites.equal_range(hash);
        for (auto it = begin; it != end; ++it) {
            const auto& item = steps[it->second - 1];
            if (item.location == site && item.control == control && item.name == name && item.op == op)
                return it->second;
        }
        if (steps.size() >= 250000 || name.size() > remaining) {
            limited = true;
            return missing;
        }
        remaining -= name.size();
        steps.push_back({std::string(name), std::string(op), site, control});
        sites.emplace(hash, Id(steps.size()));
        return Id(steps.size());
    }

    Id join(Id a, Id b) {
        if (!a || !b)
            return a ? a : b;
        if (a == missing || b == missing)
            return missing;
        if (cache.empty())
            cache.resize(4096);
        auto hash = a * 0x9e3779b1u ^ b * 0x85ebca77u;
        hash ^= hash >> 16;
        const auto last = cache[hash % cache.size()];
        if (last && joins[last - 1] == std::pair{a, b})
            return branch | (last - 1);
        if (joins.size() >= (1u << 24)) {
            limited = true;
            return missing;
        }
        joins.emplace_back(a, b);
        if (joins.size() > cache.size() && cache.size() < 1048576)
            cache.resize(cache.size() * 2);
        cache[hash % cache.size()] = Id(joins.size());
        return branch | Id(joins.size() - 1);
    }

private:
    std::vector<Fork> forks;
    std::vector<Routes> edges;
    size_t remaining = 32 * 1024 * 1024;
    std::unordered_multimap<size_t, Id> sites;
    std::vector<Id> cache;
};

} // namespace sv_cdccheck
