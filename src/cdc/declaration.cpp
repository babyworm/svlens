#include "sv-cdccheck/declaration.h"
#include "sv-cdccheck/waiver.h"

#include <yaml-cpp/yaml.h>

#include <fstream>
#include <sstream>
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
    return kind == "quasi-static" || kind == "async-input" || kind == "protocol-assumed";
}

} // namespace

bool DeclarationManager::loadFile(const std::string& path) {
    declarations_.clear();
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
    error_.clear();
    return parseYaml(yaml_content);
}

bool DeclarationManager::parseYaml(const std::string& content) {
    YAML::Node root;
    try {
        root = YAML::Load(content);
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
    const YAML::Node list = root["declarations"];
    if (!list || list.IsNull())
        return true; // "declarations:" with no entries declares nothing
    if (!list.IsSequence()) {
        error_ = "'declarations' must be a list of entries";
        return false;
    }

    std::vector<DeclarationEntry> parsed;
    std::unordered_set<std::string> ids;
    for (size_t index = 0; index < list.size(); ++index) {
        const YAML::Node node = list[index];
        if (!node.IsMap()) {
            error_ = entryLabel(index, "") + " is not a key/value mapping";
            return false;
        }
        DeclarationEntry entry;
        if (const auto id = node["id"]; id && id.IsScalar())
            entry.id = trimmed(id.Scalar());
        for (const auto& field : node) {
            const auto key = field.first.as<std::string>("");
            std::string* target = nullptr;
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
                error_ = entryLabel(index, entry.id) + ": unknown key '" + key +
                         "' (expected id, kind, signal, crossing, pattern, reason, owner, date)";
                return false;
            }
            if (field.second.IsNull()) {
                target->clear();
            } else if (field.second.IsScalar()) {
                *target = trimmed(field.second.Scalar());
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
                     " has no 'kind' (expected quasi-static, async-input, or protocol-assumed)";
            return false;
        }
        if (!knownKind(entry.kind)) {
            error_ = entryLabel(index, entry.id) + ": unknown kind '" + entry.kind +
                     "' (expected quasi-static, async-input, or protocol-assumed)";
            return false;
        }
        if (entry.reason.empty()) {
            error_ = entryLabel(index, entry.id) +
                     " has an empty 'reason'; state the design intent this declaration rests on";
            return false;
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
