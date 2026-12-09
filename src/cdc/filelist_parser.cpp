#include "sv-cdccheck/filelist_parser.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string_view>
#include <system_error>
#include <unordered_set>

namespace sv_cdccheck {

namespace fs = std::filesystem;

namespace {

struct Token {
    std::string text;
    size_t line = 0;
};

// slang options (see slang's Driver::addStandardArgs) whose value is the next
// token. Knowing them keeps "--timescale 1ns/1ps" from turning its value into
// a source path. Keep in sync with the slang version svlens builds against.
const std::unordered_set<std::string_view> kValueOptions = {
    "-U", "--undefine-macro", "--max-include-depth", "--translate-off-format",
    "--map-keyword-version", "--cmd-ignore", "--cmd-rename", "--ignore-directive",
    "--max-parse-depth", "--max-lexer-errors", "-j", "--threads",
    "--max-hierarchy-depth", "--max-generate-steps", "--max-constexpr-depth",
    "--max-constexpr-steps", "--constexpr-backtrace-limit", "--max-instance-array",
    "--max-udp-coverage-notes", "--compat", "-T", "--timing", "--timescale", "--top",
    "-G", "-L", "--defaultLibName", "-W", "--diag-column-unit", "--diag-hierarchy",
    "--diag-json", "--error-limit", "--exclude-ext", "--Mall", "--all-deps",
    "--Minclude", "--include-deps", "--Mmodule", "--module-deps",
    "--max-case-analysis-steps", "--max-loop-analysis-steps"};

// Pass-through options whose value is a (comma-separated) list of input paths;
// relative entries resolve from the filelist's directory like every other path.
const std::unordered_set<std::string_view> kPathValueOptions = {
    "--isystem", "-C", "--libmap", "--suppress-warnings", "--suppress-macro-warnings"};

bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

bool isIdentStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool isIdentChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::string resolvePath(const fs::path& base_dir, std::string_view token) {
    fs::path p{std::string(token)};
    if (p.is_relative())
        p = base_dir / p;
    return p.lexically_normal().string();
}

std::vector<std::string_view> splitList(std::string_view text, char sep) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (start <= text.size()) {
        auto end = text.find(sep, start);
        if (end == std::string_view::npos)
            end = text.size();
        if (end > start)
            parts.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return parts;
}

std::string resolveList(const fs::path& base_dir, std::string_view list) {
    std::string joined;
    for (auto part : splitList(list, ',')) {
        if (!joined.empty())
            joined += ',';
        joined += resolvePath(base_dir, part);
    }
    return joined;
}

bool looksLikeGlob(std::string_view path) {
    return path.find_first_of("*?") != std::string_view::npos ||
           path.find("...") != std::string_view::npos;
}

bool pathExists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

/// Matches token @p t against option @p name. Sets @p joined when the value is
/// part of the token ("-Idir", "--std=x"); leaves it empty when the value is
/// the next token.
bool matchOption(std::string_view t, std::string_view name, bool allowJoinedShort,
                 std::optional<std::string>& joined) {
    joined.reset();
    if (t == name)
        return true;
    if (!t.starts_with(name))
        return false;
    if (name.starts_with("--")) {
        if (t.size() > name.size() && t[name.size()] == '=') {
            joined = std::string(t.substr(name.size() + 1));
            return true;
        }
        return false;
    }
    if (allowJoinedShort && t.size() > name.size()) {
        joined = std::string(t.substr(name.size()));
        return true;
    }
    return false;
}

/// Splits filelist text into tokens. Returns false and sets @p error on an
/// unterminated quote or comment, or an undefined environment variable.
bool tokenize(std::string_view text, const std::string& where, std::vector<Token>& tokens,
              std::string& error) {
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);

    size_t line = 1;
    std::string current;
    bool inToken = false;
    bool inQuotes = false;
    size_t tokenLine = 0;
    size_t quoteLine = 0;

    auto begin = [&] {
        if (!inToken) {
            inToken = true;
            tokenLine = line;
        }
    };
    auto flush = [&] {
        if (inToken) {
            tokens.push_back({std::move(current), tokenLine});
            current.clear();
            inToken = false;
        }
    };

    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const char next = i + 1 < text.size() ? text[i + 1] : '\0';

        if (!inQuotes) {
            if (isSpace(c)) {
                flush();
                if (c == '\n')
                    ++line;
                continue;
            }
            if (!inToken && (c == '#' || (c == '/' && next == '/'))) {
                while (i + 1 < text.size() && text[i + 1] != '\n')
                    ++i;
                continue;
            }
            if (!inToken && c == '/' && next == '*') {
                const size_t startLine = line;
                const auto close = text.find("*/", i + 2);
                if (close == std::string_view::npos) {
                    error = "unterminated /* comment in " + where + ":" + std::to_string(startLine);
                    return false;
                }
                for (size_t j = i; j < close; ++j)
                    if (text[j] == '\n')
                        ++line;
                i = close + 1;
                continue;
            }
        }

        if (c == '"') {
            begin();
            inQuotes = !inQuotes;
            if (inQuotes)
                quoteLine = line;
            continue;
        }

        if (c == '\\' && (next == '"' || next == '\\' || next == '$' ||
                          (!inQuotes && (next == ' ' || next == '\t')))) {
            begin();
            current += next;
            ++i;
            continue;
        }

        if (c == '$') {
            std::string name;
            size_t last = i;
            if (next == '{' || next == '(') {
                const char closing = next == '{' ? '}' : ')';
                const auto close = text.find(closing, i + 2);
                const auto eol = text.find('\n', i + 2);
                if (close != std::string_view::npos && (eol == std::string_view::npos || close < eol)) {
                    name = std::string(text.substr(i + 2, close - (i + 2)));
                    last = close;
                }
            } else if (isIdentStart(next)) {
                size_t j = i + 1;
                while (j < text.size() && isIdentChar(text[j]))
                    ++j;
                name = std::string(text.substr(i + 1, j - (i + 1)));
                last = j - 1;
            }
            if (!name.empty()) {
                const char* value = std::getenv(name.c_str());
                if (!value) {
                    error = "undefined environment variable '" + name + "' in " + where + ":" +
                            std::to_string(line);
                    return false;
                }
                begin();
                current += value;
                i = last;
                continue;
            }
        }

        if (c == '\n')
            ++line;
        begin();
        current += c;
    }

    if (inQuotes) {
        error = "unterminated double quote in " + where + ":" + std::to_string(quoteLine);
        return false;
    }
    flush();
    return true;
}

/// Shows @p p relative to the current directory when it lies below it.
std::string displayPath(const fs::path& p) {
    std::error_code ec;
    auto cwd = fs::current_path(ec);
    if (!ec) {
        auto rel = p.lexically_relative(cwd);
        if (!rel.empty() && *rel.begin() != "..")
            return rel.string();
    }
    return p.string();
}

class Parser {
public:
    explicit Parser(FilelistResult& result) : result_(result) {}

    /// Reads one filelist. @p shown is the name used in messages,
    /// @p referencedFrom is "parent.f:line" for nested filelists.
    bool parseFile(const fs::path& path, const std::string& shown,
                   const std::string& referencedFrom, const std::string& token, int depth) {
        const auto absPath = fs::absolute(path).lexically_normal();
        auto openError = [&](std::string_view reason) {
            std::string message = "cannot open filelist '" + shown + "'";
            if (!referencedFrom.empty())
                message += " (referenced from " + referencedFrom + ", resolved to '" +
                           absPath.string() + "')";
            message += ": ";
            message += reason;
            result_.error = std::move(message);
            if (!referencedFrom.empty() && fs::path(token).is_relative() &&
                pathExists(fs::current_path() / token)) {
                result_.hints.push_back(
                    "'" + token + "' exists relative to the current directory, but svlens resolves "
                    "-f/-F paths inside a filelist from the directory of the filelist that "
                    "contains them (" + displayPath(absPath.parent_path()) + ")");
            }
            return false;
        };

        std::error_code ec;
        if (!fs::exists(absPath, ec))
            return openError("no such file");
        if (fs::is_directory(absPath, ec))
            return openError("is a directory");

        std::ifstream file(absPath, std::ios::binary);
        if (!file.is_open())
            return openError("cannot be read");

        auto canonical = fs::weakly_canonical(absPath, ec);
        if (ec)
            canonical = absPath;
        for (const auto& active : stack_) {
            if (active == canonical) {
                result_.error = "filelist '" + shown + "' is included again from " +
                                referencedFrom +
                                " while it is still being read (circular -f/-F reference)";
                return false;
            }
        }

        std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        stack_.push_back(canonical);
        const bool ok = parseContent(content, absPath.parent_path(), shown, depth);
        stack_.pop_back();
        return ok;
    }

    bool parseContent(std::string_view content, const fs::path& baseDir, const std::string& where,
                      int depth) {
        std::vector<Token> tokens;
        if (!tokenize(content, where, tokens, result_.error))
            return false;

        size_t cwdOnlyPaths = 0;

        for (size_t i = 0; i < tokens.size(); ++i) {
            const std::string& t = tokens[i].text;
            if (t.empty()) // "" or a variable that expands to nothing
                continue;
            const std::string location = where + ":" + std::to_string(tokens[i].line);

            // Returns the joined value or consumes the next token as the value.
            auto valueOf = [&](std::string_view option,
                               std::optional<std::string>& joined) -> std::optional<std::string> {
                if (joined)
                    return joined;
                if (i + 1 >= tokens.size()) {
                    result_.error = "option '" + std::string(option) + "' in " + location +
                                    " is missing its value";
                    return std::nullopt;
                }
                return tokens[++i].text;
            };

            std::optional<std::string> joined;

            if (t.starts_with("+incdir+")) {
                for (auto dir : splitList(std::string_view(t).substr(8), '+'))
                    result_.include_dirs.push_back(resolvePath(baseDir, dir));
                continue;
            }
            if (t.starts_with("+define+")) {
                for (auto def : splitList(std::string_view(t).substr(8), '+'))
                    result_.defines.emplace_back(def);
                continue;
            }
            if (t.starts_with("+libext+")) {
                for (auto ext : splitList(std::string_view(t).substr(8), '+'))
                    result_.lib_extensions.emplace_back(ext);
                continue;
            }
            if (matchOption(t, "-I", true, joined) ||
                matchOption(t, "--include-directory", false, joined)) {
                auto value = valueOf(t, joined);
                if (!value)
                    return false;
                for (auto dir : splitList(*value, ','))
                    result_.include_dirs.push_back(resolvePath(baseDir, dir));
                continue;
            }
            if (matchOption(t, "-D", true, joined) ||
                matchOption(t, "--define-macro", false, joined)) {
                auto value = valueOf(t, joined);
                if (!value)
                    return false;
                if (!value->empty())
                    result_.defines.push_back(*value);
                continue;
            }
            if (matchOption(t, "--std", false, joined)) {
                auto value = valueOf(t, joined);
                if (!value)
                    return false;
                result_.language_version = *value;
                continue;
            }
            if (matchOption(t, "-y", false, joined) || matchOption(t, "--libdir", false, joined)) {
                auto value = valueOf(t, joined);
                if (!value)
                    return false;
                for (auto dir : splitList(*value, ','))
                    result_.library_dirs.push_back(resolvePath(baseDir, dir));
                continue;
            }
            if (matchOption(t, "-v", false, joined) || matchOption(t, "--libfile", false, joined)) {
                auto value = valueOf(t, joined);
                if (!value)
                    return false;
                for (auto file : splitList(*value, ','))
                    result_.library_files.push_back(resolvePath(baseDir, file));
                continue;
            }
            if (matchOption(t, "-Y", true, joined) || matchOption(t, "--libext", false, joined)) {
                auto value = valueOf(t, joined);
                if (!value)
                    return false;
                result_.lib_extensions.push_back(*value);
                continue;
            }
            if (t == "-f" || t == "-F") {
                auto value = valueOf(t, joined);
                if (!value)
                    return false;
                if (depth + 1 > FilelistParser::MAX_RECURSION) {
                    result_.error = "filelist nesting is deeper than " +
                                    std::to_string(FilelistParser::MAX_RECURSION) +
                                    " levels at " + location;
                    return false;
                }
                const fs::path nested = resolvePath(baseDir, *value);
                if (!parseFile(nested, displayPath(nested), location, *value, depth + 1))
                    return false;
                continue;
            }
            if (t.starts_with("-") || t.starts_with("+")) {
                const auto eq = t.find('=');
                const std::string_view name = eq == std::string::npos
                                                  ? std::string_view(t)
                                                  : std::string_view(t).substr(0, eq);
                if (eq != std::string::npos && kPathValueOptions.contains(name)) {
                    result_.extra_args.push_back(
                        std::string(name) + "=" +
                        resolveList(baseDir, std::string_view(t).substr(eq + 1)));
                    continue;
                }
                result_.extra_args.push_back(t);
                if (eq == std::string::npos &&
                    (kValueOptions.contains(name) || kPathValueOptions.contains(name))) {
                    auto value = valueOf(t, joined);
                    if (!value)
                        return false;
                    result_.extra_args.push_back(kPathValueOptions.contains(name)
                                                     ? resolveList(baseDir, *value)
                                                     : *value);
                }
                continue;
            }

            auto resolved = resolvePath(baseDir, t);
            if (fs::path(t).is_relative() && !looksLikeGlob(t) && !pathExists(resolved) &&
                pathExists(fs::current_path() / t)) {
                if (cwdOnlyPaths++ == 0) {
                    result_.hints.push_back(
                        "'" + t + "' (" + location + ") was resolved to '" + resolved +
                        "', which does not exist, but it does exist relative to the current "
                        "directory. svlens resolves relative paths inside a filelist from the "
                        "directory of that filelist (" + displayPath(baseDir) +
                        "); write the path relative to it, or use an absolute or $VARIABLE path");
                }
            }
            result_.source_files.push_back(std::move(resolved));
        }
        if (cwdOnlyPaths > 1) {
            result_.hints.push_back(std::to_string(cwdOnlyPaths - 1) + " more path(s) in " + where +
                                    " exist only relative to the current directory");
        }
        return true;
    }

private:
    FilelistResult& result_;
    std::vector<fs::path> stack_;
};

} // namespace

FilelistResult FilelistParser::parse(const fs::path& filelist_path) {
    FilelistResult result;
    Parser parser(result);
    parser.parseFile(filelist_path, filelist_path.string(), "", filelist_path.string(), 0);
    return result;
}

FilelistResult FilelistParser::parseString(const std::string& content,
                                            const fs::path& base_dir) {
    FilelistResult result;
    Parser parser(result);
    parser.parseContent(content, fs::absolute(base_dir), "<filelist>", 0);
    return result;
}

} // namespace sv_cdccheck
