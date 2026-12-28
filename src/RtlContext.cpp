#include "RtlContext.h"
#include "CommonCli.h"
#include "JsonUtils.h"

#include <slang/text/CharInfo.h>
#include <slang/text/SourceManager.h>
#include <map>

namespace {
constexpr size_t maxSites = 131072;
constexpr size_t maxLine = 4096;
constexpr size_t maxBytes = 8 * 1024 * 1024;
constexpr size_t radius = 3;

// A malformed comment must not turn the entire embedded JSON into invalid UTF-8.
bool validUtf8(std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        if (static_cast<unsigned char>(text[i]) < 128) {
            ++i;
            continue;
        }
        char bytes[4]{};
        text.copy(bytes, 4, i);
        uint32_t code;
        int error, length;
        slang::utf8Decode(bytes, &code, &error, length);
        if (error)
            return false;
        i += length;
    }
    return true;
}
} // namespace

void RtlContext::add(slang::SourceLocation location) {
    if (!manager_ || !location.valid() || location == slang::SourceLocation::NoLocation)
        return;
    // Keep the caller's order so diagnostics consume the budget before the
    // surrounding graph. Avoid expanding the same macro for every instance.
    if (sites_.size() == maxSites) {
        truncated_ |= !seen_.contains(location);
        return;
    }
    if (seen_.insert(location).second)
        sites_.push_back(location);
}

void RtlContext::write(std::ostream& out) const {
    // Store each escaped line once. An empty value marks an ambiguous location
    // when two line directives map different code to the same file and line.
    std::map<std::string, std::map<size_t, std::string>> files;
    bool truncated = truncated_;
    size_t remaining = maxBytes - 32;
    std::string_view previousName;
    auto file = files.end();
    for (const auto location : sites_) {
        const auto site = manager_->getFullyExpandedLoc(location);
        if (!site.valid())
            continue;
        const auto id = site.buffer();
        auto text = manager_->getSourceText(id);
        if (text.ends_with('\0'))
            text.remove_suffix(1);
        if (site.offset() >= text.size())
            continue;
        const auto name = manager_->getFileName(site);
        if (name.empty())
            continue;
        if (site != location && (manager_->getFileName(location) != name ||
                                 manager_->getLineNumber(location) != manager_->getLineNumber(site))) {
            truncated = true;
            continue;
        }
        if (name != previousName) {
            if (name.size() > maxLine || !validUtf8(name)) {
                truncated = true;
                continue;
            }
            file = files.try_emplace(svlens::jsonStr(commoncli::reportPath(std::string(name)))).first;
            previousName = name;
        }

        // Work from the byte offset, never from a possibly remapped line number.
        size_t start = site.offset() + 1 - manager_->getColumnNumber(site);
        size_t preceding = 0;
        while (start > 0 && preceding < radius) {
            size_t stop = start - 1;
            if (stop && text[stop] != text[stop - 1] && (text[stop - 1] == '\r' || text[stop - 1] == '\n'))
                --stop;
            start = text.substr(0, stop).find_last_of("\r\n") + 1;
            ++preceding;
        }
        for (size_t i = 0; i <= preceding + radius && start < text.size(); ++i) {
            const slang::SourceLocation loc(id, start);
            const auto line = text.substr(start, text.find_first_of("\r\n", start) - start);
            start += line.size() + 1;
            if (start < text.size() && text[start - 1] != text[start] && (text[start] == '\r' || text[start] == '\n'))
                ++start;
            if (manager_->getFileName(loc) != name)
                continue;
            const auto number = manager_->getLineNumber(loc);
            auto [it, inserted] = file->second.try_emplace(number);
            auto& value = it->second;
            if (line.size() > maxLine || !validUtf8(line)) {
                truncated = true;
                value.clear();
                continue;
            }
            auto escaped = svlens::jsonStr(std::string(line));
            if (!inserted) {
                if (value != escaped) {
                    truncated = true;
                    value.clear();
                }
                continue;
            }
            const size_t bytes = file->first.size() + std::to_string(number).size() + escaped.size() + 5;
            if (bytes >= remaining) {
                truncated = true;
                remaining = 0;
                break;
            }
            remaining -= bytes;
            value = std::move(escaped);
        }
        if (!remaining)
            break;
    }
    out << R"({"lines":[)";
    bool first = true;
    for (const auto& [path, lines] : files) {
        for (const auto& [number, value] : lines) {
            if (value.empty())
                continue;
            if (!first)
                out << ',';
            out << '[' << path << ',' << number << ',' << value << ']';
            first = false;
        }
    }
    out << R"(],"truncated":)" << (truncated ? "true}" : "false}");
}
