#include "ConventionChecker.h"
#include <cctype>
#include <fmt/core.h>
#include <yaml-cpp/yaml.h>

#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <vector>

namespace connect {

namespace {

[[noreturn]] void badConvention(const std::string& path, const std::string& why) {
    throw std::runtime_error(fmt::format("convention file '{}': {}", path, why));
}

// String-valued key: a scalar, or null (`key:` with no value) meaning "".
std::string stringValue(const YAML::Node& node, const std::string& key, const std::string& path) {
    if (node.IsNull())
        return {};
    if (!node.IsScalar())
        badConvention(path, fmt::format("key '{}' must be a string", key));
    return node.as<std::string>();
}

template <typename T>
T typedValue(const YAML::Node& node, const std::string& key, const char* typeName, const std::string& path) {
    if (!node.IsScalar())
        badConvention(path, fmt::format("key '{}' must be {}", key, typeName));
    try {
        return node.as<T>();
    } catch (const YAML::Exception&) {
        badConvention(path, fmt::format("key '{}' must be {}, got '{}'", key, typeName, node.as<std::string>()));
    }
}

// Nested legacy form `input: { prefix: i_ }`.
std::string nestedPrefix(const YAML::Node& node, const std::string& key, const std::string& path) {
    if (!node.IsMap())
        badConvention(path, fmt::format("key '{}' must be a mapping with a 'prefix' entry", key));
    std::string prefix;
    for (const auto& child : node) {
        const auto childKey = child.first.as<std::string>();
        if (childKey != "prefix")
            badConvention(path, fmt::format("unknown key '{}.{}' (allowed: {}.prefix)", key, childKey, key));
        prefix = stringValue(child.second, key + ".prefix", path);
    }
    return prefix;
}

std::vector<std::string> splitCsv(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < s.size()) {
        size_t end = s.find(',', start);
        if (end == std::string::npos)
            end = s.size();
        size_t b = start, e = end;
        while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
        if (b < e)
            out.emplace_back(s, b, e - b);
        start = end + 1;
    }
    return out;
}

// Fresh review R1 + R2 MINOR: ReDoS heuristic regex moved out of the
// per-call lambda.  The inner static literal either compiles at
// process start or never; wrapping the construction in try/catch on
// every call was dead code.  Construction here is guarded once at
// static-init; consumers see std::nullopt if the literal somehow
// failed to compile (no real compiler will hit that branch).
const std::optional<std::regex>& altQuantRegex() {
    static const std::optional<std::regex> re = []() -> std::optional<std::regex> {
        try {
            return std::regex(R"(\([^)]*\|[^)]*[+*][^)]*\)\s*[+*])");
        } catch (const std::regex_error&) {
            return std::nullopt;
        }
    }();
    return re;
}

// Round 39 review (R4 H1): defensive ReDoS cap. Patterns longer than 256
// chars or with the canonical catastrophic-backtracking signature --
// alternation inside a group that itself has a quantifier outside, e.g.
// `(a+|b+)+`, `(.*|x)+` -- are rejected; an adversarial convention.yaml
// could otherwise stall the run. Plain repetitions such as `(_[a-z]+)*`
// appear in routine clock/reset patterns and are accepted.
bool looksLikeRedos(const std::string& pattern) {
    if (pattern.size() > 256)
        return true;
    const auto& altQuant = altQuantRegex();
    if (altQuant && std::regex_search(pattern, *altQuant))
        return true;
    // Three+ consecutive quantifier characters (`+++`, `***`) are never
    // well-formed ECMAScript and serve as a cheap syntactic canary.
    int run = 0;
    for (char c : pattern) {
        if (c == '+' || c == '*') {
            if (++run >= 3)
                return true;
        } else {
            run = 0;
        }
    }
    return false;
}

// A pattern the checker cannot use would otherwise become an INFO finding
// that --fail-on warn hides, silently disabling the rule: reject it here.
void validatePattern(const std::string& path, const char* key, const std::string& pattern) {
    if (pattern.empty())
        return;
    if (looksLikeRedos(pattern))
        badConvention(path, fmt::format("key '{}' regex is rejected: longer than 256 characters or a "
                                        "nested-quantifier (ReDoS) pattern such as (a|b+)+",
                                        key));
    try {
        std::regex compiled(pattern);
    } catch (const std::regex_error& e) {
        badConvention(path, fmt::format("key '{}' has an invalid regex '{}': {}", key, pattern, e.what()));
    }
}

// Observations whose scopePath is a source file, not an instance path:
// they come from the source-text and syntax scanners and have no port.
bool isFileScoped(StyleObservation::Kind kind) {
    using K = StyleObservation::Kind;
    switch (kind) {
        case K::LineTooLong:
        case K::HardTab:
        case K::TrailingWhitespace:
        case K::MultipleModulesPerFile:
        case K::FileNameMismatch:
        case K::BareIntegerLiteral:
        case K::WildcardPortConnection:
            return true;
        default:
            return false;
    }
}

// Whether the convention rules ask for this style observation to be
// reported. The extractor and scanners record observations regardless of
// the rules file; every kind maps to the key that enables it, so a custom
// or prefix-only file controls exactly which style rules run.
bool styleRuleEnabled(StyleObservation::Kind kind, const ConventionRules& rules) {
    using K = StyleObservation::Kind;
    switch (kind) {
        case K::LegacyAlwaysBlock:      return rules.prohibitLegacyAlways;
        case K::AnonymousEnum:          return rules.prohibitAnonymousEnums;
        case K::UnnamedGenerateBlock:   return rules.requireNamedGenerateBlocks;
        case K::ParameterNameViolation: return !rules.parameterCasePattern.empty();
        case K::TypedefSuffixViolation: return !rules.typedefSuffixPattern.empty();
        case K::ResetPolarityBad:       return rules.enforceResetStyle;
        case K::MissingDSuffix:         return !rules.combInputSuffix.empty();
        case K::WildcardPortConnection: return rules.prohibitWildcardPortConnections;
        case K::BareIntegerLiteral:     return rules.requireSizedLiterals;
        case K::MissingQSuffix:         return !rules.regOutputSuffix.empty();
        case K::BannedStateType:        return rules.prohibitTwoStateTypes;
        case K::MissingCaseDefault:     return rules.requireCaseDefault;
        case K::MissingUniqueCase:      return rules.requireUniqueCase;
        case K::LineTooLong:            return rules.maxLineLength > 0;
        case K::HardTab:                return rules.prohibitHardTabs;
        case K::TrailingWhitespace:     return rules.prohibitTrailingWhitespace;
        case K::MultipleModulesPerFile: return rules.prohibitMultipleModulesPerFile;
        case K::FileNameMismatch:       return rules.enforceFileModuleMatch;
    }
    return false;
}

} // namespace

ConventionRules loadConventionRules(const std::string& yamlPath) {
    // yaml-cpp throws on malformed/adversarial YAML (deep nesting, anchor
    // cycles, EOF mid-document); surface it as a runtime_error naming the
    // file so the caller reports it instead of aborting.
    YAML::Node root;
    try {
        root = YAML::LoadFile(yamlPath);
    } catch (const YAML::BadFile&) {
        badConvention(yamlPath, "cannot be opened");
    } catch (const YAML::Exception& e) {
        badConvention(yamlPath, std::string("YAML parse error: ") + e.what());
    }
    if (!root || !root.IsMap())
        badConvention(yamlPath, "expected a YAML mapping at the root");

    ConventionRules rules;
    // A typo must fail loudly: an ignored key silently changes which
    // rules run, and every convention INFO counts toward the exit code.
    try {
        for (const auto& entry : root) {
            const auto key = entry.first.as<std::string>();
            const auto& value = entry.second;
            auto str = [&] { return stringValue(value, key, yamlPath); };
            auto flag = [&] { return typedValue<bool>(value, key, "true or false", yamlPath); };

            if (key == "input_prefix" || key == "inputPrefix")
                rules.inputPrefix = str();
            else if (key == "output_prefix" || key == "outputPrefix")
                rules.outputPrefix = str();
            else if (key == "instance_prefix" || key == "instancePrefix")
                rules.instancePrefix = str();
            else if (key == "input")
                rules.inputPrefix = nestedPrefix(value, key, yamlPath);
            else if (key == "output")
                rules.outputPrefix = nestedPrefix(value, key, yamlPath);
            else if (key == "instance")
                rules.instancePrefix = nestedPrefix(value, key, yamlPath);
            else if (key == "clock_pattern")
                rules.clockPattern = str();
            else if (key == "reset_pattern")
                rules.resetPattern = str();
            else if (key == "active_low_suffix")
                rules.activeLowSuffix = str();
            else if (key == "lowercase_port_names")
                rules.lowercasePortNames = flag();
            else if (key == "parameter_case_pattern")
                rules.parameterCasePattern = str();
            else if (key == "typedef_suffix_pattern")
                rules.typedefSuffixPattern = str();
            // Suffix fields accept a comma-separated list of alternates
            // ("_o,_po,_no") for differential-pair and compound markers.
            else if (key == "input_suffix")
                rules.inputSuffixes = splitCsv(str());
            else if (key == "output_suffix")
                rules.outputSuffixes = splitCsv(str());
            else if (key == "inout_suffix")
                rules.inoutSuffixes = splitCsv(str());
            else if (key == "reg_output_suffix" || key == "comb_input_suffix") {
                const std::string supported = key == "reg_output_suffix" ? "_q" : "_d";
                const auto suffix = str();
                if (!suffix.empty() && suffix != supported)
                    badConvention(yamlPath, fmt::format("key '{}' supports only \"{}\" or \"\" (got \"{}\")", key,
                                                        supported, suffix));
                (key == "reg_output_suffix" ? rules.regOutputSuffix : rules.combInputSuffix) = suffix;
            } else if (key == "require_sized_literals")
                rules.requireSizedLiterals = flag();
            else if (key == "prohibit_legacy_always")
                rules.prohibitLegacyAlways = flag();
            else if (key == "prohibit_anonymous_enums")
                rules.prohibitAnonymousEnums = flag();
            else if (key == "prohibit_two_state_types")
                rules.prohibitTwoStateTypes = flag();
            else if (key == "require_named_generate_blocks")
                rules.requireNamedGenerateBlocks = flag();
            else if (key == "enforce_reset_style")
                rules.enforceResetStyle = flag();
            else if (key == "require_unique_case")
                rules.requireUniqueCase = flag();
            else if (key == "require_case_default")
                rules.requireCaseDefault = flag();
            else if (key == "prohibit_wildcard_port_connections")
                rules.prohibitWildcardPortConnections = flag();
            else if (key == "reject_digit_only_suffix")
                rules.rejectDigitOnlySuffix = flag();
            else if (key == "max_line_length")
                rules.maxLineLength = typedValue<int>(value, key, "an integer", yamlPath);
            else if (key == "prohibit_hard_tabs")
                rules.prohibitHardTabs = flag();
            else if (key == "prohibit_trailing_whitespace")
                rules.prohibitTrailingWhitespace = flag();
            else if (key == "prohibit_multiple_modules_per_file")
                rules.prohibitMultipleModulesPerFile = flag();
            else if (key == "enforce_file_module_match")
                rules.enforceFileModuleMatch = flag();
            else
                badConvention(yamlPath, fmt::format("unknown key '{}' (see 'svlens help conn' for the convention keys)",
                                                    key));
        }
    } catch (const YAML::Exception& e) {
        badConvention(yamlPath, std::string("malformed value: ") + e.what());
    }
    validatePattern(yamlPath, "clock_pattern", rules.clockPattern);
    validatePattern(yamlPath, "reset_pattern", rules.resetPattern);
    validatePattern(yamlPath, "parameter_case_pattern", rules.parameterCasePattern);
    validatePattern(yamlPath, "typedef_suffix_pattern", rules.typedefSuffixPattern);
    return rules;
}

ConventionChecker::ConventionChecker(const ConventionRules& rules) : rules_(rules) {}

std::vector<Issue> ConventionChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;

    // Round 36 lowRISC-style: pre-compile regexes once and cache. An
    // invalid pattern skips its check and is reported as exactly one
    // CONVENTION INFO entry thanks to the `attempted` flag on the cache.
    // Rules loaded from YAML were already validated by
    // loadConventionRules; this guard covers rules built in code.
    auto tryCompileCached = [&issues](const std::string& pattern, const char* label,
                                      CachedRegex& cache) -> const std::regex* {
        if (pattern.empty())
            return nullptr;
        if (cache.attempted)
            return cache.re ? &*cache.re : nullptr;
        cache.attempted = true;
        if (looksLikeRedos(pattern)) {
            Issue issue;
            issue.type = Issue::Type::CONVENTION;
            issue.severity = Issue::Severity::INFO;
            issue.detail = fmt::format("convention rule '{}' rejected (length {} or "
                                       "nested-quantifier ReDoS signature) -- skipping",
                                       label, pattern.size());
            issues.push_back(std::move(issue));
            return nullptr;
        }
        try {
            cache.re.emplace(pattern);
            return &*cache.re;
        } catch (const std::regex_error& e) {
            Issue issue;
            issue.type = Issue::Type::CONVENTION;
            issue.severity = Issue::Severity::INFO;
            issue.detail = fmt::format(
                "convention rule '{}' has invalid regex '{}': {}",
                label, pattern, e.what());
            issues.push_back(std::move(issue));
            return nullptr;
        }
    };

    const std::regex* clockRe = tryCompileCached(rules_.clockPattern, "clock_pattern", cachedClock_);
    const std::regex* resetRe = tryCompileCached(rules_.resetPattern, "reset_pattern", cachedReset_);

    // Check port naming conventions
    for (auto& port : graph.allPorts) {
        // Round 36: lowRISC-style auxiliary checks fire BEFORE the
        // direction-prefix check so a name that matches a clock or
        // reset pattern is excused from the i_/o_ requirement.
        bool isClockLike = clockRe && std::regex_match(port.portName, *clockRe);
        bool isResetLike = resetRe && std::regex_match(port.portName, *resetRe);

        if (rules_.lowercasePortNames) {
            for (char c : port.portName) {
                if (c >= 'A' && c <= 'Z') {
                    Issue issue;
                    issue.type = Issue::Type::CONVENTION;
                    issue.severity = Issue::Severity::INFO;
                    issue.port = port;
                    issue.detail = fmt::format(
                        "port '{}' is not lowercase (lowRISC-style requires "
                        "snake_case)", port.portName);
                    issues.push_back(std::move(issue));
                    break;
                }
            }
        }

        // Active-low suffix: a port whose name ends with the suffix
        // should be a reset OR an explicit active-low signal.
        // Heuristic: just verify the suffix appears on at least the
        // declared reset; we cannot detect intent without semantic
        // info, so emit only when activeLowSuffix is configured AND
        // the port is in `In` direction yet does NOT match either
        // the clock or reset patterns -- a defensive informational
        // hint.
        if (!rules_.activeLowSuffix.empty() &&
            port.direction == slang::ast::ArgumentDirection::In &&
            port.portName.ends_with(rules_.activeLowSuffix) &&
            !isResetLike && !isClockLike) {
            Issue issue;
            issue.type = Issue::Type::CONVENTION;
            issue.severity = Issue::Severity::INFO;
            issue.port = port;
            issue.detail = fmt::format(
                "input port '{}' has active-low suffix '{}' but does not "
                "match the configured reset/clock pattern -- verify intent",
                port.portName, rules_.activeLowSuffix);
            issues.push_back(std::move(issue));
        }

        // Round 37 reject_digit_only_suffix: lowRISC prohibits names
        // ending with `_<digit>+` (e.g., `foo_1`, `bar_2`). Pipeline
        // stages should use `q2`, `q3` (joined to `_q`) instead.
        if (rules_.rejectDigitOnlySuffix) {
            // Match `_[0-9]+$` -- underscore followed by digits to EOL.
            const auto& nm = port.portName;
            auto pos = nm.rfind('_');
            if (pos != std::string::npos && pos + 1 < nm.size()) {
                bool all_digits = true;
                for (size_t i = pos + 1; i < nm.size(); ++i) {
                    if (!std::isdigit(static_cast<unsigned char>(nm[i]))) {
                        all_digits = false;
                        break;
                    }
                }
                if (all_digits) {
                    Issue issue;
                    issue.type = Issue::Type::CONVENTION;
                    issue.severity = Issue::Severity::INFO;
                    issue.port = port;
                    issue.detail = fmt::format(
                        "port '{}' has `_<digit>` suffix (lowRISC prohibits "
                        "this; use `_q2`/`_q3` for pipeline stages)",
                        port.portName);
                    issues.push_back(std::move(issue));
                }
            }
        }

        // Round 37 lowRISC suffix mode: a port matches the direction
        // contract when the prefix OR ANY suffix is satisfied. All
        // empty disables the per-direction check entirely.
        auto matches_direction =
            [&](const std::string& prefix,
                const std::vector<std::string>& suffixes) {
                if (prefix.empty() && suffixes.empty())
                    return true;  // no rule -> accept anything
                if (!prefix.empty() && port.portName.starts_with(prefix))
                    return true;
                for (const auto& sfx : suffixes) {
                    if (!sfx.empty() && port.portName.ends_with(sfx))
                        return true;
                }
                return false;
            };
        auto direction_msg =
            [](const std::string& prefix,
               const std::vector<std::string>& suffixes,
               std::string& out) {
                std::string sfx_label;
                for (size_t i = 0; i < suffixes.size(); ++i) {
                    if (suffixes[i].empty()) continue;
                    if (!sfx_label.empty()) sfx_label += " | ";
                    sfx_label += "'" + suffixes[i] + "'";
                }
                if (!prefix.empty() && !sfx_label.empty()) {
                    out = "expected prefix '" + prefix + "' or suffix " +
                          sfx_label;
                } else if (!prefix.empty()) {
                    out = "expected prefix '" + prefix + "'";
                } else {
                    out = "expected suffix " + sfx_label;
                }
            };

        // Direction-prefix/suffix: skip when the port is a recognized
        // clock or reset (those have their own naming pattern).
        if (port.direction == slang::ast::ArgumentDirection::In) {
            if (isClockLike || isResetLike)
                continue;
            if (!matches_direction(rules_.inputPrefix, rules_.inputSuffixes)) {
                std::string contract;
                direction_msg(rules_.inputPrefix, rules_.inputSuffixes, contract);
                Issue issue;
                issue.type = Issue::Type::CONVENTION;
                issue.severity = Issue::Severity::INFO;
                issue.port = port;
                issue.detail = fmt::format(
                    "input port '{}' does not follow naming convention ({})",
                    port.portName, contract);
                issues.push_back(std::move(issue));
            }
        } else if (port.direction == slang::ast::ArgumentDirection::Out) {
            if (!matches_direction(rules_.outputPrefix, rules_.outputSuffixes)) {
                std::string contract;
                direction_msg(rules_.outputPrefix, rules_.outputSuffixes, contract);
                Issue issue;
                issue.type = Issue::Type::CONVENTION;
                issue.severity = Issue::Severity::INFO;
                issue.port = port;
                issue.detail = fmt::format(
                    "output port '{}' does not follow naming convention ({})",
                    port.portName, contract);
                issues.push_back(std::move(issue));
            }
        } else if (port.direction == slang::ast::ArgumentDirection::InOut) {
            // Round 37: explicit `_io` suffix list for bidirectional
            // ports. No prefix counterpart; only check when configured.
            if (!rules_.inoutSuffixes.empty()) {
                bool ok = false;
                for (const auto& sfx : rules_.inoutSuffixes) {
                    if (!sfx.empty() && port.portName.ends_with(sfx)) {
                        ok = true; break;
                    }
                }
                if (!ok) {
                    std::string sfx_label;
                    for (size_t i = 0; i < rules_.inoutSuffixes.size(); ++i) {
                        if (rules_.inoutSuffixes[i].empty()) continue;
                        if (!sfx_label.empty()) sfx_label += " | ";
                        sfx_label += "'" + rules_.inoutSuffixes[i] + "'";
                    }
                    Issue issue;
                    issue.type = Issue::Type::CONVENTION;
                    issue.severity = Issue::Severity::INFO;
                    issue.port = port;
                    issue.detail = fmt::format(
                        "inout port '{}' does not follow naming convention "
                        "(expected suffix {})",
                        port.portName, sfx_label);
                    issues.push_back(std::move(issue));
                }
            }
        }
    }

    // Check instance naming conventions. Round 37: skip the top
    // module path because the top is the user-named DUT, not an
    // instantiation site subject to the `u_` prefix rule.
    std::set<std::string> checkedInstances;
    for (auto& port : graph.allPorts) {
        const auto& path = port.instancePath;
        if (checkedInstances.contains(path))
            continue;
        checkedInstances.insert(path);
        if (path == graph.topModule)
            continue;

        // Extract the last component of the instance path (after last '.')
        std::string instName = path;
        auto dotPos = path.rfind('.');
        if (dotPos != std::string::npos) {
            instName = path.substr(dotPos + 1);
        }

        if (!rules_.instancePrefix.empty() &&
            !instName.starts_with(rules_.instancePrefix)) {
            Issue issue;
            issue.type = Issue::Type::CONVENTION;
            issue.severity = Issue::Severity::INFO;
            // Anchor on the instance itself ("<parent>.<inst>"), not on an
            // arbitrary port of it; the parent scope is where it is named.
            issue.port.instancePath = dotPos != std::string::npos ? path.substr(0, dotPos) : std::string{};
            issue.port.portName = instName;
            issue.port.direction = port.direction;
            for (const auto& inst : graph.instances) {
                if (inst.scopePath == issue.port.instancePath && inst.name == instName) {
                    issue.port.location = inst.location;
                    break;
                }
            }
            issue.detail = fmt::format(
                "instance '{}' does not follow naming convention (expected prefix '{}')",
                instName, rules_.instancePrefix);
            issues.push_back(std::move(issue));
        }
    }

    // Round 38 US-38D: parameter case pattern check. Uses the same
    // tryCompileCached guard added at the top of this function for
    // malformed patterns.
    const std::regex* paramRe = tryCompileCached(rules_.parameterCasePattern, "parameter_case_pattern", cachedParam_);
    if (paramRe) {
        for (const auto& cap : graph.parameters) {
            if (cap.name.empty()) continue;
            if (!std::regex_match(cap.name, *paramRe)) {
                Issue issue;
                issue.type = Issue::Type::CONVENTION;
                issue.severity = Issue::Severity::INFO;
                PortInfo p;
                p.instancePath = cap.scopePath;
                p.portName = cap.name;
                p.location = cap.location;
                issue.port = std::move(p);
                issue.detail = fmt::format(
                    "parameter '{}' does not follow naming convention "
                    "(expected pattern '{}')",
                    cap.name, rules_.parameterCasePattern);
                issues.push_back(std::move(issue));
            }
        }
    }

    // Round 38 US-38E: typedef suffix pattern check.
    const std::regex* typedefRe =
        tryCompileCached(rules_.typedefSuffixPattern, "typedef_suffix_pattern", cachedTypedef_);
    if (typedefRe) {
        for (const auto& cap : graph.typedefs) {
            if (cap.name.empty()) continue;
            if (!std::regex_search(cap.name, *typedefRe)) {
                Issue issue;
                issue.type = Issue::Type::CONVENTION;
                issue.severity = Issue::Severity::INFO;
                PortInfo p;
                p.instancePath = cap.scopePath;
                p.portName = cap.name;
                p.location = cap.location;
                issue.port = std::move(p);
                issue.detail = fmt::format(
                    "typedef '{}' does not follow naming convention "
                    "(expected suffix pattern '{}')",
                    cap.name, rules_.typedefSuffixPattern);
                issues.push_back(std::move(issue));
            }
        }
    }

    // Round 38: surface ConnectionExtractor / scanner style observations.
    // Each style rule runs only when the convention YAML enables it (see
    // styleRuleEnabled), and the `_q` rule is reported once per register
    // (the extractor sees every assignment, e.g. the reset and the update
    // branch of the same always_ff).
    using Kind = StyleObservation::Kind;
    std::set<std::pair<std::string, std::string>> seenRegisters;
    for (const auto& obs : graph.styleObservations) {
        if (!styleRuleEnabled(obs.kind, rules_))
            continue;
        if (obs.kind == Kind::MissingQSuffix && !seenRegisters.emplace(obs.scopePath, obs.name).second)
            continue;

        Issue issue;
        issue.type = Issue::Type::CONVENTION;
        issue.severity = Issue::Severity::INFO;
        issue.port.location = obs.location;
        if (isFileScoped(obs.kind)) {
            // Source-text findings have a file and line but no port; their
            // report locator is `file:line` (see Issue::subject).
            issue.file = obs.scopePath;
        } else {
            issue.port.instancePath = obs.scopePath;
            issue.port.portName = obs.name.empty() ? std::string("<no-name>") : obs.name;
        }
        issue.detail = obs.detail;
        // Propagate line/column so JSON consumers get structured
        // fields instead of having to regex-parse detail.
        issue.lineNumber = obs.lineNumber;
        issue.columnNumber = obs.columnNumber;
        issues.push_back(std::move(issue));
    }

    return issues;
}

} // namespace connect
