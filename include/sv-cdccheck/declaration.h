#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sv_cdccheck {

/// A signal declaration from the YAML declaration file (--declare).
///
/// A declaration is SGDC-style intent that structure alone cannot prove:
/// the named source is quasi-static, an asynchronous input whose receiver
/// tolerates the crossing, or covered by a protocol assumption. It only
/// downgrades a matching asynchronous VIOLATION/CAUTION to INFO; it is not
/// structural evidence and the report says so.
struct DeclarationEntry {
    std::string id;       // e.g., "DECL-001" (required)
    std::string kind;     // quasi-static | async-input | protocol-assumed (required)
    std::string signal;   // glob matched against the source signal only
    std::string crossing; // "src -> dest"; each side is a glob
    std::string pattern;  // glob matched against either endpoint
    std::string reason;   // required, non-empty
    std::string owner;
    std::string date;        // e.g., "2026-01-15"
    std::string source_file; // optional SGDC source path for unused warnings
    size_t source_line = 0;  // optional 1-based SGDC line
};

/// A directed divided-clock edge offset. This is never a signal selector.
struct ClockPhase {
    std::string id;
    std::string source_domain;
    std::string dest_domain;
    std::string source_edge;
    std::string dest_edge;
    std::string reason;
    std::string owner;
    std::string date;
    int64_t offset_ps = 0;
};

/// Manages declarations loaded from YAML files.
///
/// File format (parsed with yaml-cpp, so comments and quoting follow YAML):
///   declarations:
///     - id: DECL-001                        # required
///       kind: quasi-static                  # required, a signal declaration
///       signal: "top.u_otp_ctrl.*.dout_gate_q"  # and/or pattern / crossing
///       reason: "written once at init"      # required, non-empty
///       owner: "alice"                      # optional
///       date: "2026-01-15"                  # optional
///
/// A divided-clock entry requires source_domain, dest_domain, source_edge,
/// dest_edge and offset_ps in place of signal selectors.
/// Signal declarations require signal / pattern / crossing. When several
/// are given, any one matching is enough (as with waiver crossing/pattern).
/// Patterns use the same globs as waivers: '*' matches any run of
/// characters (dots included), '?' matches one character, and a pattern
/// without wildcards must match exactly.
class DeclarationManager {
public:
    /// Load a declaration file. Returns false (see error()) when the file
    /// cannot be read, is not valid YAML, is an empty document (0 bytes,
    /// comments only, '---'), or contains an entry that is not usable.
    /// 'declarations: []' loads and declares nothing.
    bool loadFile(const std::string& path);

    /// Parse declaration YAML from a string. Returns false on a validation
    /// error; 'declarations: []' parses to no entries.
    bool loadString(const std::string& yaml_content);

    /// Human-readable reason for the last load failure ("" when it succeeded).
    const std::string& error() const { return error_; }

    /// Indices into getDeclarations() of every matching entry, in file
    /// order. The first one is the declaration that applies; the rest are
    /// shadowed by it.
    std::vector<size_t> findDeclarationIndices(const std::string& source_signal, const std::string& dest_signal) const;

    /// Append an extra signal declaration (for example from SGDC quasi_static).
    void addDeclaration(DeclarationEntry entry) { declarations_.push_back(std::move(entry)); }

    const std::vector<DeclarationEntry>& getDeclarations() const { return declarations_; }
    const std::vector<ClockPhase>& getClockPhases() const { return clock_phases_; }

private:
    std::vector<DeclarationEntry> declarations_;
    std::vector<ClockPhase> clock_phases_;
    std::string error_;

    bool parseYaml(const std::string& content);
};

} // namespace sv_cdccheck
