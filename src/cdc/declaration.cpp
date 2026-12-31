#include "sv-cdccheck/declaration.h"
#include "sv-cdccheck/waiver.h"

#include <yaml-cpp/yaml.h>

#include <array>
#include <charconv>
#include <fstream>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_set>

namespace sv_cdccheck {

namespace {

std::string trimmed(const std::string& s) {
    const auto start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos)
        return "";
    const auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

std::string entryLabel(size_t index, const std::string& id) {
    std::string label = "declaration entry #" + std::to_string(index + 1);
    if (!id.empty())
        label += " (id " + id + ")";
    return label;
}

bool knownKind(const std::string& kind) {
    return kind == "quasi-static" || kind == "async-input" || kind == "protocol-assumed" || kind == "divided-clock";
}

bool literalDomain(std::string_view name) {
    if (name.empty() || name.find_first_of("*?{} \t\r\n\f\v") != std::string_view::npos)
        return false;
    // Numeric selects are literal parts of elaborated names, e.g. top.gen[1].clk.
    for (size_t pos = 0; (pos = name.find_first_of("[]", pos)) != std::string_view::npos; ++pos) {
        if (pos == 0 || name[pos] != '[')
            return false;
        const auto end = name.find_first_not_of("0123456789", pos + 1);
        if (end == std::string_view::npos || end == pos + 1 || name[end] != ']')
            return false;
        pos = end;
    }
    return true;
}

bool parseOffset(std::string_view text, int64_t& offset) {
    // from_chars accepts a minus but not a plus. Do not allow two signs.
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-'))
            return false;
    }
    const auto* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, offset, 10);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

} // namespace

bool DeclarationManager::loadFile(const std::string& path) {
    declarations_.clear();
    clock_phases_.clear();
    error_.clear();
    std::ifstream file(path);
    if (!file.is_open()) {
        error_ = "cannot open file";
        return false;
    }
    std::stringstream content;
    content << file.rdbuf();
    if (file.bad()) {
        error_ = "cannot read file";
        return false;
    }
    return parseYaml(content.str());
}

bool DeclarationManager::loadString(const std::string& yaml_content) {
    declarations_.clear();
    clock_phases_.clear();
    error_.clear();
    return parseYaml(yaml_content);
}

bool DeclarationManager::parseYaml(const std::string& content) {
    YAML::Node root;
    try {
        const auto documents = YAML::LoadAll(content);
        if (documents.size() > 1) {
            error_ = "expected a single YAML document with a 'declarations:' list";
            return false;
        }
        if (!documents.empty())
            root = documents.front();
    } catch (const YAML::Exception& ex) {
        error_ = "invalid YAML at line " + std::to_string(ex.mark.line + 1) + ": " + ex.msg;
        return false;
    }
    // Like --waiver, an empty document is almost always the wrong path; a
    // gating input must not silently become "no declarations".
    if (!root || root.IsNull()) {
        error_ = "the file is empty or holds only comments (an empty YAML document); expected a top-level "
                 "'declarations:' list (write 'declarations: []' to declare nothing)";
        return false;
    }
    if (!root.IsMap()) {
        error_ = "expected a top-level 'declarations:' list";
        return false;
    }
    for (const auto& item : root) {
        const auto key = item.first.as<std::string>("");
        if (key != "declarations") {
            error_ = "unknown top-level key '" + key + "' (expected 'declarations')";
            if (key == "waivers")
                error_ += "; this looks like a waiver file -- pass it with --waiver, not --declare";
            return false;
        }
    }
    if (root.size() > 1) {
        error_ = "duplicate top-level key 'declarations'";
        return false;
    }
    const YAML::Node list = root["declarations"];
    if (!list || list.IsNull())
        return true; // "declarations:" with no entries declares nothing
    if (!list.IsSequence()) {
        error_ = "'declarations' must be a list of entries";
        return false;
    }

    std::vector<DeclarationEntry> parsed;
    std::vector<ClockPhase> phases;
    std::set<std::array<std::string, 4>> phaseKeys;
    std::unordered_set<std::string> ids;
    for (size_t index = 0; index < list.size(); ++index) {
        const YAML::Node node = list[index];
        if (!node.IsMap()) {
            error_ = entryLabel(index, "") + " is not a key/value mapping";
            return false;
        }
        DeclarationEntry entry;
        ClockPhase phase;
        std::string offset;
        std::unordered_set<std::string> fields;
        if (const auto id = node["id"]; id && id.IsScalar())
            entry.id = trimmed(id.Scalar());
        for (const auto& field : node) {
            const auto key = field.first.as<std::string>("");
            if (!fields.insert(key).second) {
                error_ = entryLabel(index, entry.id) + ": duplicate key '" + key + "'";
                return false;
            }
            std::string* target = nullptr;
            bool literal = false;
            if (key == "id")
                target = &entry.id;
            else if (key == "kind")
                target = &entry.kind;
            else if (key == "signal")
                target = &entry.signal;
            else if (key == "crossing")
                target = &entry.crossing;
            else if (key == "pattern")
                target = &entry.pattern;
            else if (key == "reason")
                target = &entry.reason;
            else if (key == "owner")
                target = &entry.owner;
            else if (key == "date")
                target = &entry.date;
            else {
                literal = true;
                if (key == "source_domain")
                    target = &phase.source_domain;
                else if (key == "dest_domain")
                    target = &phase.dest_domain;
                else if (key == "source_edge")
                    target = &phase.source_edge;
                else if (key == "dest_edge")
                    target = &phase.dest_edge;
                else if (key == "offset_ps")
                    target = &offset;
                else {
                    error_ = entryLabel(index, entry.id) + ": unknown key '" + key + "'";
                    return false;
                }
            }
            if (field.second.IsNull()) {
                target->clear();
            } else if (field.second.IsScalar()) {
                *target = literal ? field.second.Scalar() : trimmed(field.second.Scalar());
            } else {
                error_ = entryLabel(index, entry.id) + ": '" + key + "' must be a single value";
                return false;
            }
        }
        if (entry.id.empty()) {
            error_ = entryLabel(index, "") + " has no 'id'";
            return false;
        }
        if (!ids.insert(entry.id).second) {
            error_ = entryLabel(index, entry.id) + ": duplicate id";
            return false;
        }
        if (entry.kind.empty()) {
            error_ = entryLabel(index, entry.id) +
                     " has no 'kind' (expected quasi-static, async-input, protocol-assumed, or divided-clock)";
            return false;
        }
        if (!knownKind(entry.kind)) {
            error_ = entryLabel(index, entry.id) + ": unknown kind '" + entry.kind +
                     "' (expected quasi-static, async-input, protocol-assumed, or divided-clock)";
            return false;
        }
        if (entry.reason.empty()) {
            error_ = entryLabel(index, entry.id) +
                     " has an empty 'reason'; state the design intent this declaration rests on";
            return false;
        }
        if (entry.kind == "divided-clock") {
            const auto label = entryLabel(index, entry.id);
            for (const auto* selector : {"signal", "pattern", "crossing"}) {
                if (fields.contains(selector)) {
                    error_ = label + ": divided-clock does not allow '" + selector + "'";
                    return false;
                }
            }
            if (!literalDomain(phase.source_domain) || !literalDomain(phase.dest_domain)) {
                error_ = label + ": 'source_domain' and 'dest_domain' require exact names without whitespace or globs";
                return false;
            }
            auto validEdge = [](const auto& edge) { return edge == "posedge" || edge == "negedge"; };
            if (!validEdge(phase.source_edge) || !validEdge(phase.dest_edge)) {
                error_ = label + ": 'source_edge' and 'dest_edge' must be posedge or negedge";
                return false;
            }
            if (!parseOffset(offset, phase.offset_ps)) {
                error_ = label + ": 'offset_ps' must be a signed 64-bit decimal integer";
                return false;
            }
            if (!phaseKeys.insert({phase.source_domain, phase.dest_domain, phase.source_edge, phase.dest_edge})
                     .second) {
                error_ = label + ": duplicate divided-clock domain and edge pair";
                return false;
            }
            phase.id = std::move(entry.id);
            phase.reason = std::move(entry.reason);
            phase.owner = std::move(entry.owner);
            phase.date = std::move(entry.date);
            phases.push_back(std::move(phase));
            continue;
        }
        for (const auto* field : {"source_domain", "dest_domain", "source_edge", "dest_edge", "offset_ps"}) {
            if (fields.contains(field)) {
                error_ = entryLabel(index, entry.id) + ": '" + field + "' requires kind divided-clock";
                return false;
            }
        }
        if (entry.signal.empty() && entry.crossing.empty() && entry.pattern.empty()) {
            error_ = entryLabel(index, entry.id) + " needs a 'signal', a 'crossing', or a 'pattern'";
            return false;
        }
        if (!entry.crossing.empty() && entry.crossing.find("->") == std::string::npos) {
            error_ =
                entryLabel(index, entry.id) + ": crossing '" + entry.crossing + "' must have the form 'source -> dest'";
            return false;
        }
        parsed.push_back(std::move(entry));
    }
    declarations_ = std::move(parsed);
    clock_phases_ = std::move(phases);
    return true;
}

std::vector<size_t> DeclarationManager::findDeclarationIndices(const std::string& source_signal,
                                                               const std::string& dest_signal) const {
    std::vector<size_t> matches;
    for (size_t i = 0; i < declarations_.size(); ++i) {
        const auto& d = declarations_[i];
        // signal names the declared source only; pattern matches either
        // endpoint, as in a waiver.
        if ((!d.signal.empty() && WaiverManager::matchPattern(d.signal, source_signal)) ||
            (!d.crossing.empty() && WaiverManager::matchCrossing(d.crossing, source_signal, dest_signal)) ||
            (!d.pattern.empty() && (WaiverManager::matchPattern(d.pattern, source_signal) ||
                                    WaiverManager::matchPattern(d.pattern, dest_signal))))
            matches.push_back(i);
    }
    return matches;
}

} // namespace sv_cdccheck
