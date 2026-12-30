#pragma once

#include "sv-cdccheck/types.h"
#include <slang/text/SourceLocation.h>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <vector>

namespace sv_cdccheck {

// Keep one location as an example even when several upstream inputs
// were cut. The flags cover all causes seen at this destination.
struct TraceGap {
    static constexpr uint8_t feedback = 1, origins = 2, traversal = 4;
    static constexpr size_t maxOrigins = 4096, maxExpansions = 100000;
    static constexpr uint8_t storageRows = 8, storageIterations = 16, storageBindings = 32, storageProjections = 64;
    static constexpr size_t maxRows = 256, maxIterations = 256, maxBindings = 4096, maxProjections = 4096;
    static constexpr struct StorageLimit {
        uint8_t bit;
        const char* kind;
        const char* label;
        size_t limit;
    } storageLimits[] = {
        {storageRows, "storage_row_limit", "row", maxRows},
        {storageIterations, "storage_iteration_limit", "loop iteration", maxIterations},
        {storageBindings, "storage_binding_limit", "index binding", maxBindings},
        {storageProjections, "storage_projection_limit", "row projection", maxProjections},
    };
    uint8_t issues = 0;
    slang::SourceLocation site;

    explicit operator bool() const { return issues != 0; }
    void merge(TraceGap other) {
        issues |= other.issues;
        if (!site.valid())
            site = other.site;
    }
};

// Compact address description for a bounded, in-range indexed read.
// Only recorded steps pay for this. No AST references survive analysis.
struct IndexedRead {
    int32_t left, right;
    int64_t elements, element_bits;
    uint64_t base, variable;
    bool down;

    int64_t packedStart(int64_t index) const {
        const auto subscript = index - (down ? elements - 1 : 0);
        return left >= right ? subscript - right : right - subscript - elements + 1;
    }

    // The same order drives projection and the exported address table.
    bool visit(auto&& fn) const {
        uint64_t subset = 0;
        do {
            const int64_t index = int64_t(base | subset);
            if (!fn(index, packedStart(index)))
                return false;
            subset = (subset - variable) & variable;
        } while (subset);
        return true;
    }
};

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
        bool possible;
        std::string write_guard;
    };
    struct Fork {
        Id prefix = 0;
        Id replacement = 0;
    };
    struct Routes {
        Id primary = 0;
        Fork fork;
        BitRoute bits;
        BitRoute alternate;
        // Empty when all mappings use primary. Otherwise indexed like FFEdge::bit_routes.
        std::vector<Id> witnesses;
    };
    std::vector<Step> steps;
    std::unordered_map<Id, IndexedRead> indexed_reads;
    std::vector<std::pair<Id, Id>> joins;
    std::map<std::string, TraceGap> incomplete;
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

    // When two paths meet at the write itself neither needs a shared suffix.
    Id wholeAlternate(Id primary, Id split) const {
        if (!split || forks[split - 1].prefix != primary)
            return 0;
        return forks[split - 1].replacement;
    }

    // Called before appending a new mapping. Repeated inputs can improve
    // the examples but must never shift the indices of later mappings.
    void record(FFEdge& edge, Id path, Id split, const BitRoute& bits, bool fresh) {
        const bool first = !edge.display_path;
        recordExample(edge.display_path, path, split, bits);
        if (!edge.display_path)
            return;
        auto& saved = edges[edge.display_path - 1];
        if (first)
            saved.witnesses.resize(edge.bit_routes.size(), 0);
        if (!fresh)
            return;
        if (saved.witnesses.empty() && path != saved.primary)
            saved.witnesses.resize(edge.bit_routes.size(), saved.primary);
        if (!saved.witnesses.empty())
            saved.witnesses.push_back(path == missing ? 0 : path);
    }

    const Routes& routes(Id handle) const { return edges.at(handle - 1); }

private:
    void recordExample(Id& handle, Id path, Id split, const BitRoute& bits) {
        if (!path || path == missing)
            return;
        if (!handle) {
            // Coalesced prefixes have identical bit ranges and roles by construction.
            edges.push_back({path, split ? forks[split - 1] : Fork{}, bits, bits, {}});
            handle = Id(edges.size());
            return;
        }
        auto& saved = edges[handle - 1];
        if (saved.bits.control != saved.alternate.control)
            return;
        // Prefer opposite roles, then distinct paths, then a second lane
        // mapping through the same expression (e.g. a concatenation).
        if (bits.control != saved.bits.control || (path != saved.primary && !saved.fork.replacement)) {
            saved.fork = {saved.primary, path};
            saved.alternate = bits;
        } else if (split && !saved.fork.replacement) {
            saved.fork = forks[split - 1];
            saved.alternate = bits;
        } else if (!saved.fork.replacement && saved.alternate == saved.bits) {
            saved.alternate = bits;
        }
    }

public:
    Id step(std::string_view name, std::string_view op, slang::SourceLocation site, bool control, bool possible,
            std::string_view write_guard = {}) {
        // Different lanes of the same assignment share one displayed hop.
        const auto hash = std::hash<std::string_view>{}(name) ^ std::hash<slang::SourceLocation>{}(site);
        const auto [begin, end] = sites.equal_range(hash);
        for (auto it = begin; it != end; ++it) {
            const auto& item = steps[it->second - 1];
            if (item.location == site && item.control == control && item.possible == possible && item.name == name &&
                item.op == op && item.write_guard == write_guard)
                return it->second;
        }
        if (steps.size() >= 250000 || name.size() + write_guard.size() > remaining) {
            limited = true;
            return missing;
        }
        remaining -= name.size() + write_guard.size();
        steps.push_back({std::string(name), std::string(op), site, control, possible, std::string(write_guard)});
        sites.emplace(hash, Id(steps.size()));
        return Id(steps.size());
    }

    // Cache eviction can give an identical sequence a different join
    // ID. Stop at the comparison budget and keep both paths in doubt.
    bool samePath(Id a, Id b) const {
        unsigned remaining = 64;
        auto equal = [&](auto&& self, Id left, Id right) -> bool {
            if (left == right)
                return true;
            if (!remaining || left == missing || right == missing || !(left & branch) || !(right & branch))
                return false;
            --remaining;
            const auto [l0, l1] = joins[left & ~branch];
            const auto [r0, r1] = joins[right & ~branch];
            return self(self, l0, r0) && self(self, l1, r1);
        };
        return equal(equal, a, b);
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
        // Repeated projections interleave many launch sites. A single
        // colliding key must not evict a hot fragment and all its parents.
        const auto mask = cache.size() - 1;
        size_t slot = hash & mask;
        for (unsigned i = 0; i < 8; ++i) {
            const auto index = (hash + i) & mask;
            const auto last = cache[index];
            if (!last) {
                slot = index;
                break;
            }
            if (joins[last - 1] == std::pair{a, b})
                return branch | (last - 1);
            if (last < cache[slot])
                slot = index;
        }
        if (joins.size() >= (1u << 24)) {
            limited = true;
            return missing;
        }
        joins.emplace_back(a, b);
        cache[slot] = Id(joins.size());
        if (joins.size() > cache.size() && cache.size() < 1048576)
            cache.resize(cache.size() * 2);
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
