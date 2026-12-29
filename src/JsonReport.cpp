#include "JsonReport.h"
#include "CommonCli.h"
#include <slang/text/SourceManager.h>
#include <fmt/format.h>
#include <string>
#include <unordered_map>

namespace connect {

namespace {

std::string escapeJson(const std::string& s) {
    std::string result;
    result.reserve(s.size());
    for (unsigned char c : s) {
        switch (c) {
            case '"':  result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '<':  result += "\\u003c"; break;
            default:
                if (c < 0x20)
                    result += fmt::format("\\u{:04x}", c);
                else
                    result += static_cast<char>(c);
                break;
        }
    }
    return result;
}

std::string portRange(const PortInfo& p) {
    if (p.width <= 1) return p.fullPath();
    return fmt::format("{}[{}:0]", p.fullPath(), p.width - 1);
}

struct IssueLocation {
    std::string file;
    uint32_t line = 0;
    uint32_t column = 0;
};

IssueLocation locate(slang::SourceLocation location, const ReportData& data) {
    if (!data.sourceManager || !location.valid())
        return {};
    const auto& manager = *data.sourceManager;
    const std::string file(manager.getFileName(location));
    return {file.empty() ? "" : commoncli::reportPath(file), static_cast<uint32_t>(manager.getLineNumber(location)),
            static_cast<uint32_t>(manager.getColumnNumber(location))};
}

struct OpenPortContext {
    const char* kind;
    const char* description;
    IssueLocation site;
};

std::optional<OpenPortContext> openPortContext(const Issue& issue, const ReportData& data) {
    if (issue.type != Issue::Type::DANGLING_OUTPUT)
        return std::nullopt;
    const auto it = data.graph.openPorts.find(issue.subject());
    if (it == data.graph.openPorts.end())
        return std::nullopt;
    const auto site = locate(it->second.location, data);
    if (site.file.empty() || !site.line || !site.column)
        return std::nullopt;
    using Kind = ConnectionGraph::OpenPort::Kind;
    switch (it->second.kind) {
    case Kind::ExplicitOpen:
        return OpenPortContext{"explicit_open", "Explicitly open port", site};
    case Kind::EmptyPositional:
        return OpenPortContext{"empty_positional", "Empty positional slot", site};
    case Kind::Omitted:
        return OpenPortContext{"omitted", "Port omitted from instance", site};
    }
    return std::nullopt;
}

// File/line/column for an issue. A file is paired with a line only when
// the line belongs to that file: text-anchored findings carry their own
// file; otherwise the port location supplies the file, and an explicit
// issue line is trusted with it only if it is that location's line (an
// explicit line can come from a different syntax node).
IssueLocation locate(const Issue& issue, const ReportData& data) {
    IssueLocation loc{{}, issue.lineNumber, issue.columnNumber};
    if (!issue.file.empty()) {
        loc.file = commoncli::reportPath(issue.file);
        return loc;
    }
    const auto port = locate(issue.port.location, data);
    if (issue.lineNumber != 0 && issue.lineNumber != port.line)
        return loc;
    loc.file = port.file;
    loc.line = port.line;
    if (loc.column == 0)
        loc.column = port.column;
    return loc;
}

void writeWaiver(std::ostream& out, const WaiverRef& w) {
    out << "{";
    out << fmt::format("\"kind\": \"{}\"", escapeJson(w.kind));
    out << fmt::format(", \"file\": \"{}\"", escapeJson(commoncli::reportPath(w.file)));
    if (w.line)
        out << fmt::format(", \"line\": {}", w.line);
    if (w.index)
        out << fmt::format(", \"index\": {}", w.index);
    if (!w.id.empty())
        out << fmt::format(", \"id\": \"{}\"", escapeJson(w.id));
    out << fmt::format(", \"type\": \"{}\"", escapeJson(w.type));
    out << fmt::format(", \"match\": \"{}\"", escapeJson(w.match));
    out << fmt::format(", \"reason\": \"{}\"", escapeJson(w.reason));
    if (!w.owner.empty())
        out << fmt::format(", \"owner\": \"{}\"", escapeJson(w.owner));
    if (!w.date.empty())
        out << fmt::format(", \"date\": \"{}\"", escapeJson(w.date));
    out << "}";
}

std::vector<BitRange> undrivenBits(const Issue& issue, const ReportData& data) {
    if (issue.type != Issue::Type::UNDRIVEN_INPUT && issue.type != Issue::Type::UNDRIVEN_NET)
        return {};
    const auto it = data.graph.undrivenBits.find(issue.subject());
    if (it != data.graph.undrivenBits.end())
        return it->second;
    if (issue.port.width)
        return {{0, issue.port.width - 1}};
    return {};
}

void writeBitRanges(std::ostream& out, const std::vector<BitRange>& bits, const char* name) {
    out << '\"' << name << "\": [";
    for (size_t i = 0; i < bits.size(); ++i)
        out << (i ? ", " : "") << fmt::format("{{\"low\": {}, \"high\": {}}}", bits[i].low, bits[i].high);
    out << "]";
}

// A path-level loss can span two distinct implicit conversions at the ports.
void writePortWidths(std::ostream& out, const Issue& issue, const ConnectionGraph& graph) {
    if (issue.type != Issue::Type::WIDTH_MISMATCH || graph.implicitWidthChanges.empty())
        return;
    bool written = false;
    auto emit = [&](const PortInfo& port) {
        const auto actual = graph.implicitWidthChanges.find(port.fullPath());
        if (actual == graph.implicitWidthChanges.end())
            return;
        const auto direction = port.direction == slang::ast::ArgumentDirection::In ? "input" : "output";
        out << (written ? ", " : "      \"port_widths\": [");
        out << fmt::format("{{\"port\": \"{}\", \"direction\": \"{}\", \"formal_width\": {}, \"actual_width\": {}}}",
                           escapeJson(actual->first), direction, port.width, actual->second.width);
        written = true;
    };
    if (issue.connection) {
        emit(issue.connection->source);
        emit(issue.connection->dest);
    } else {
        emit(issue.port);
    }
    if (written)
        out << "],\n";
}

void writeIssue(std::ostream& out, const Issue& issue, const ReportData& data) {
    out << "    {\n";
    out << fmt::format("      \"type\": \"{}\",\n", Issue::typeToString(issue.type));
    out << fmt::format("      \"severity\": \"{}\",\n", Issue::severityToString(issue.severity));
    if (!issue.ruleId.empty())
        out << fmt::format("      \"rule_id\": \"{}\",\n", escapeJson(issue.ruleId));
    out << fmt::format("      \"port\": \"{}\",\n", escapeJson(issue.subject()));
    if (auto open = openPortContext(issue, data)) {
        out << fmt::format(
            "      \"open_port\": {{\"kind\": \"{}\", \"file\": \"{}\", \"line\": {}, \"column\": {}}},\n", open->kind,
            escapeJson(open->site.file), open->site.line, open->site.column);
    }
    auto binding = [&](const char* key, const PortInfo& port) {
        const auto loc = locate(port.binding, data);
        if (!loc.file.empty() && loc.line)
            out << fmt::format("      \"{}\": {{\"file\": \"{}\", \"line\": {}, \"column\": {}}},\n", key,
                               escapeJson(loc.file), loc.line, loc.column);
    };
    if (issue.connection) {
        binding("source_binding", issue.connection->source);
        binding("dest_binding", issue.connection->dest);
    } else if (issue.port.binding.valid()) {
        if (issue.port.direction == slang::ast::ArgumentDirection::In)
            binding("dest_binding", issue.port);
        else if (issue.port.direction == slang::ast::ArgumentDirection::Out)
            binding("source_binding", issue.port);
    }
    if (!issue.sgdcTarget.empty())
        out << fmt::format("      \"sgdc_to\": \"{}\",\n", escapeJson(issue.sgdcTarget));
    if (!issue.relatedPaths.empty()) {
        out << "      \"related_paths\": [";
        for (size_t i = 0; i < issue.relatedPaths.size(); ++i) {
            const auto& path = issue.relatedPaths[i];
            out << (i ? ", " : "")
                << fmt::format("{{\"source\": \"{}\", \"dest\": \"{}\"}}", escapeJson(path.source),
                               escapeJson(path.dest));
        }
        out << "],\n";
    }
    writePortWidths(out, issue, data.graph);
    if (issue.type == Issue::Type::MULTIPLE_DRIVERS) {
        const auto it = data.graph.driverConflicts.find(issue.subject());
        if (it != data.graph.driverConflicts.end()) {
            out << "      ";
            writeBitRanges(out, it->second.overlap, "driver_overlap");
            out << ",\n";
            bool first = true;
            for (const auto& site : it->second.sites) {
                const auto loc = locate(site.location, data);
                if (loc.file.empty() || !loc.line)
                    continue;
                out << (first ? "      \"driver_sites\": [" : ", ");
                first = false;
                out << fmt::format("{{\"low\": {}, \"high\": {}, \"file\": \"{}\", \"line\": {}, \"column\": {}",
                                   site.bits.low, site.bits.high, escapeJson(loc.file), loc.line, loc.column);
                if (!site.port.empty())
                    out << fmt::format(", \"port\": \"{}\"", escapeJson(site.port));
                out << "}";
            }
            if (!first)
                out << "],\n";
        }
    }

    if (const auto bits = undrivenBits(issue, data); !bits.empty()) {
        out << "      ";
        writeBitRanges(out, bits, "undriven_bits");
        out << ",\n";
        const auto origins = data.graph.undrivenOrigins.find(issue.subject());
        if (origins != data.graph.undrivenOrigins.end()) {
            out << "      \"undriven_origins\": [";
            bool first = true;
            for (const auto& [wire, ranges] : origins->second) {
                out << (first ? "" : ", ") << "{\"signal\": \"" << escapeJson(wire) << "\", ";
                writeBitRanges(out, ranges, "bits");
                out << "}";
                first = false;
            }
            out << "],\n";
        }
    }

    if (issue.connection.has_value()) {
        const auto& conn = issue.connection.value();
        out << "      \"source\": {\n";
        out << fmt::format("        \"instance\": \"{}\",\n", escapeJson(conn.source.instancePath));
        out << fmt::format("        \"port\": \"{}\",\n", escapeJson(conn.source.portName));
        out << fmt::format("        \"width\": {}\n", conn.source.width);
        out << "      },\n";
        out << "      \"dest\": {\n";
        out << fmt::format("        \"instance\": \"{}\",\n", escapeJson(conn.dest.instancePath));
        out << fmt::format("        \"port\": \"{}\",\n", escapeJson(conn.dest.portName));
        out << fmt::format("        \"width\": {}\n", conn.dest.width);
        out << "      },\n";
    }

    out << fmt::format("      \"detail\": \"{}\"", escapeJson(issue.detail));
    const auto loc = locate(issue, data);
    if (!loc.file.empty())
        out << fmt::format(",\n      \"file\": \"{}\"", escapeJson(loc.file));
    if (loc.line != 0)
        out << fmt::format(",\n      \"line\": {}", loc.line);
    if (loc.column != 0)
        out << fmt::format(",\n      \"column\": {}", loc.column);

    if (issue.waiver) {
        out << ",\n      \"waived\": true";
        out << ",\n      \"waiver\": ";
        writeWaiver(out, *issue.waiver);
    }
    out << "\n    }";
}

void writeIssueArray(std::ostream& out, const char* name, const std::vector<Issue>& issues, const ReportData& data) {
    out << fmt::format("  \"{}\": [\n", name);
    for (size_t i = 0; i < issues.size(); ++i) {
        writeIssue(out, issues[i], data);
        if (i + 1 < issues.size())
            out << ",";
        out << "\n";
    }
    out << "  ],\n";
}

void writeDiffConnections(std::ostream& out, const char* name, const std::vector<DiffConnection>& connections,
                          bool last = false) {
    out << fmt::format("    \"{}\": [", name);
    for (size_t i = 0; i < connections.size(); ++i) {
        const auto& c = connections[i];
        out << (i ? ",\n      " : "\n      ");
        out << fmt::format("{{\"source\": \"{}\", \"dest\": \"{}\", \"status\": \"{}\"}}", escapeJson(c.source),
                           escapeJson(c.dest), escapeJson(c.status));
    }
    out << (connections.empty() ? "]" : "\n    ]") << (last ? "\n" : ",\n");
}

void writeDiffIssues(std::ostream& out, const char* name, const std::vector<DiffIssue>& issues, bool last) {
    out << fmt::format("    \"{}\": [", name);
    for (size_t i = 0; i < issues.size(); ++i) {
        const auto& d = issues[i];
        out << (i ? ",\n      " : "\n      ");
        out << fmt::format("{{\"type\": \"{}\", \"severity\": \"{}\"", escapeJson(d.type), escapeJson(d.severity));
        if (!d.ruleId.empty())
            out << fmt::format(", \"rule_id\": \"{}\"", escapeJson(d.ruleId));
        out << fmt::format(", \"port\": \"{}\"", escapeJson(d.port));
        if (!d.undrivenBits.empty()) {
            out << ", ";
            writeBitRanges(out, d.undrivenBits, "undriven_bits");
        }
        if (!d.source.empty())
            out << fmt::format(", \"source\": \"{}\"", escapeJson(d.source));
        if (!d.dest.empty())
            out << fmt::format(", \"dest\": \"{}\"", escapeJson(d.dest));
        out << fmt::format(", \"detail\": \"{}\"", escapeJson(d.detail));
        if (!d.file.empty())
            out << fmt::format(", \"file\": \"{}\"", escapeJson(d.file));
        if (d.line)
            out << fmt::format(", \"line\": {}", d.line);
        out << "}";
    }
    out << (issues.empty() ? "]" : "\n    ]") << (last ? "\n" : ",\n");
}

void writeDiff(std::ostream& out, const ReportData::Diff& diff) {
    const auto& r = diff.result;
    out << "  \"diff\": {\n";
    out << fmt::format("    \"baseline\": \"{}\",\n", escapeJson(diff.baselinePath));
    out << "    \"counts\": {";
    out << fmt::format("\"connections_added\": {}, \"connections_removed\": {}, \"connections_changed\": {}, "
                       "\"issues_added\": {}, \"issues_resolved\": {}",
                       r.added.size(), r.removed.size(), r.changed.size(), r.issuesAdded.size(),
                       r.issuesResolved.size());
    out << "},\n";
    writeDiffConnections(out, "connections_added", r.added);
    writeDiffConnections(out, "connections_removed", r.removed);
    out << "    \"connections_changed\": [";
    for (size_t i = 0; i < r.changed.size(); ++i) {
        const auto& c = r.changed[i];
        out << (i ? ",\n      " : "\n      ");
        out << fmt::format("{{\"source\": \"{}\", \"dest\": \"{}\", \"old_status\": \"{}\", \"new_status\": \"{}\", "
                           "\"old_widths\": \"{}\", \"new_widths\": \"{}\"}}",
                           escapeJson(c.source), escapeJson(c.dest), escapeJson(c.oldStatus), escapeJson(c.newStatus),
                           escapeJson(c.oldWidths), escapeJson(c.newWidths));
    }
    out << (r.changed.empty() ? "],\n" : "\n    ],\n");
    writeDiffIssues(out, "issues_added", r.issuesAdded, false);
    writeDiffIssues(out, "issues_resolved", r.issuesResolved, true);
    out << "  }\n";
}

} // anonymous namespace

std::string issueContext(const Issue& issue, const ReportData& data) {
    auto at = [](const IssueLocation& loc) {
        return loc.file.empty() || !loc.line ? std::string() : fmt::format("{}:{}:{}", loc.file, loc.line, loc.column);
    };
    auto endpoint = [&](const PortInfo& port) {
        const auto location = at(locate(port.binding, data));
        return port.fullPath() + (location.empty() ? "" : " at " + location);
    };
    std::string context;
    if (issue.connection)
        context = endpoint(issue.connection->source) + " -> " + endpoint(issue.connection->dest);
    else if (auto open = openPortContext(issue, data))
        context = fmt::format("{} at {}", open->description, at(open->site));
    else if (auto binding = at(locate(issue.port.binding, data)); !binding.empty())
        context = "Binding at " + binding;
    for (const auto& path : issue.relatedPaths)
        context += " / " + path.source + " -> " + path.dest;
    auto append = [&](const std::string& text) {
        if (!context.empty())
            context += " / ";
        context += text;
    };
    if (issue.type == Issue::Type::MULTIPLE_DRIVERS) {
        const auto conflict = data.graph.driverConflicts.find(issue.subject());
        if (conflict != data.graph.driverConflicts.end()) {
            for (const auto& site : conflict->second.sites) {
                const auto location = at(locate(site.location, data));
                if (!location.empty())
                    append(fmt::format("{} drives [{}:{}] at {}", site.port.empty() ? "Assignment" : site.port,
                                       site.bits.high, site.bits.low, location));
            }
        }
    }
    if (issue.type == Issue::Type::UNDRIVEN_INPUT) {
        if (issue.severity == Issue::Severity::WARN && data.graph.directInputGaps.contains(issue.subject()))
            append("direct partial input (--warn-partial-inputs)");
        const auto origins = data.graph.undrivenOrigins.find(issue.subject());
        if (origins != data.graph.undrivenOrigins.end()) {
            for (const auto& [wire, ranges] : origins->second)
                for (const auto& bits : ranges)
                    append(fmt::format("Undriven upstream {}[{}:{}]", wire, bits.high, bits.low));
        }
    }
    if (auto location = at(locate(issue, data)); !location.empty() && issue.file.empty())
        context += (context.empty() ? "Declaration at " : " / declaration at ") + location;
    return context;
}

std::unordered_map<std::string, std::string> connectionStatusMap(const std::vector<Issue>& active) {
    std::unordered_map<std::string, std::string> statusMap;
    for (const auto& issue : active) {
        if (issue.connection.has_value()) {
            const auto& ic = issue.connection.value();
            statusMap.emplace(ic.source.fullPath() + "|" + ic.dest.fullPath(),
                              Issue::typeToString(issue.type)); // first-hit wins
            for (const auto& path : issue.relatedPaths)
                statusMap.emplace(path.source + "|" + path.dest, Issue::typeToString(issue.type));
        }
    }
    return statusMap;
}

DiffInput diffInputFromReport(const ReportData& data) {
    DiffInput input;
    const auto statusMap = connectionStatusMap(data.active);
    auto bits = [](const std::optional<BitRange>& range) {
        return range ? fmt::format("{}:{}", range->high, range->low) : std::string();
    };
    for (const auto& conn : data.graph.connections) {
        auto it = statusMap.find(conn.source.fullPath() + "|" + conn.dest.fullPath());
        input.connections.push_back(diffConnection(portRange(conn.source), portRange(conn.dest),
                                                   it != statusMap.end() ? it->second : "OK", bits(conn.sourceBits),
                                                   bits(conn.destBits)));
    }
    for (const auto& issue : data.active) {
        DiffIssue d;
        d.type = Issue::typeToString(issue.type);
        d.severity = Issue::severityToString(issue.severity);
        d.ruleId = issue.ruleId;
        d.port = issue.subject();
        if (issue.connection) {
            d.source = issue.connection->source.fullPath();
            d.dest = issue.connection->dest.fullPath();
        } else if (!issue.sgdcTarget.empty()) {
            d.source = d.port;
            d.dest = issue.sgdcTarget;
        }
        d.detail = issue.detail;
        d.undrivenBits = undrivenBits(issue, data);
        const auto loc = locate(issue, data);
        d.file = loc.file;
        d.line = loc.line;
        input.issues.push_back(std::move(d));
    }
    return input;
}

void JsonReportGenerator::generate(const ReportData& data, std::ostream& out) const {
    int totalConnections = static_cast<int>(data.graph.connections.size());

    out << "{\n";
    out << fmt::format("  \"version\": \"{}\",\n", kConnectReportVersion);
    out << fmt::format("  \"tool_version\": \"{}\",\n", SVLENS_VERSION);
    out << fmt::format("  \"top\": \"{}\",\n", escapeJson(data.topModule));

    // Summary
    out << "  \"summary\": {\n";
    out << fmt::format("    \"connections_analyzed\": {},\n", totalConnections);
    out << fmt::format("    \"errors\": {},\n", data.errorCount());
    out << fmt::format("    \"warnings\": {},\n", data.warnCount());
    out << fmt::format("    \"info\": {},\n", data.infoCount());
    out << fmt::format("    \"bit_flow_gap_count\": {},\n", data.graph.bitFlowGapCount);
    out << "    \"bit_flow_gap_reasons\": {";
    size_t reasonIndex = 0;
    for (const auto& [reason, count] : data.graph.bitFlowGapReasons) {
        if (reasonIndex++ > 0)
            out << ", ";
        out << fmt::format("\"{}\": {}", escapeJson(reason), count);
    }
    out << "},\n";
    out << fmt::format("    \"waived\": {}\n", static_cast<int>(data.waived.size()));
    out << "  },\n";

    // Issues: active ones count toward the summary and exit code; waived
    // ones are kept with their waiver provenance for re-review.
    writeIssueArray(out, "issues", data.active, data);
    writeIssueArray(out, "waived_issues", data.waived, data);
    out << "  \"unused_waivers\": [";
    for (size_t i = 0; i < data.unusedWaivers.size(); ++i) {
        out << (i ? ",\n    " : "\n    ");
        writeWaiver(out, data.unusedWaivers[i]);
    }
    out << (data.unusedWaivers.empty() ? "],\n" : "\n  ],\n");

    // Analysis (optional)
    if (data.analysis.has_value()) {
        const auto& analysis = data.analysis.value();
        out << "  \"analysis\": {\n";
        out << fmt::format("    \"overall_score\": {:.2f},\n", analysis.overallScore);
        out << fmt::format("    \"total_ports\": {},\n", analysis.totalPorts);
        out << fmt::format("    \"total_connections\": {},\n", analysis.totalConnections);
        out << fmt::format("    \"total_issues\": {},\n", analysis.totalIssues);

        // Module health
        out << "    \"module_health\": [\n";
        for (size_t i = 0; i < analysis.moduleHealth.size(); ++i) {
            const auto& m = analysis.moduleHealth[i];
            out << "      {\n";
            out << fmt::format("        \"instance\": \"{}\",\n", escapeJson(m.instancePath));
            out << fmt::format("        \"name\": \"{}\",\n", escapeJson(m.shortName));
            out << fmt::format("        \"total_ports\": {},\n", m.totalPorts);
            out << fmt::format("        \"connected\": {},\n", m.connectedPorts);
            out << fmt::format("        \"errors\": {},\n", m.errorCount);
            out << fmt::format("        \"warnings\": {},\n", m.warnCount);
            out << fmt::format("        \"score\": {:.2f}\n", m.score);
            out << "      }";
            if (i + 1 < analysis.moduleHealth.size()) out << ",";
            out << "\n";
        }
        out << "    ],\n";

        // Coupling
        out << "    \"coupling\": [\n";
        for (size_t i = 0; i < analysis.coupling.size(); ++i) {
            const auto& c = analysis.coupling[i];
            out << "      {\n";
            out << fmt::format("        \"source\": \"{}\",\n", escapeJson(c.srcModule));
            out << fmt::format("        \"dest\": \"{}\",\n", escapeJson(c.dstModule));
            out << fmt::format("        \"connections\": {}\n", c.connectionCount);
            out << "      }";
            if (i + 1 < analysis.coupling.size()) out << ",";
            out << "\n";
        }
        out << "    ],\n";

        // Risks
        out << "    \"risks\": [\n";
        for (size_t i = 0; i < analysis.risks.size(); ++i) {
            const auto& r = analysis.risks[i];
            out << "      {\n";
            out << fmt::format("        \"level\": \"{}\",\n", RiskItem::levelToString(r.level));
            out << fmt::format("        \"type\": \"{}\",\n", Issue::typeToString(r.issue.type));
            out << fmt::format("        \"port\": \"{}\",\n", escapeJson(r.issue.subject()));
            out << fmt::format("        \"reason\": \"{}\"\n", escapeJson(r.reason));
            out << "      }";
            if (i + 1 < analysis.risks.size()) out << ",";
            out << "\n";
        }
        out << "    ]\n";

        out << "  },\n";
    }

    // Build issue status lookup: O(I) build, O(1) per connection
    const auto issueStatusMap = connectionStatusMap(data.active);

    // Connections
    out << "  \"connections\": [\n";
    for (size_t i = 0; i < data.graph.connections.size(); ++i) {
        const auto& conn = data.graph.connections[i];

        // O(1) status lookup
        auto key = conn.source.fullPath() + "|" + conn.dest.fullPath();
        auto it = issueStatusMap.find(key);
        std::string status = (it != issueStatusMap.end()) ? it->second : "OK";

        out << "    {\n";
        out << fmt::format("      \"source\": \"{}\",\n", escapeJson(portRange(conn.source)));
        out << fmt::format("      \"dest\": \"{}\",\n", escapeJson(portRange(conn.dest)));
        out << fmt::format("      \"kind\": \"{}\",\n", conn.kind == ConnectionKind::Direct ? "direct" : "approximate");
        if (conn.sourceBits)
            out << fmt::format("      \"source_bits\": {{\"low\": {}, \"high\": {}}},\n", conn.sourceBits->low,
                               conn.sourceBits->high);
        if (conn.destBits)
            out << fmt::format("      \"dest_bits\": {{\"low\": {}, \"high\": {}}},\n", conn.destBits->low,
                               conn.destBits->high);
        if (conn.kind == ConnectionKind::Approximate && !conn.destBits && !data.graph.selectorBits.empty()) {
            auto selectors = data.graph.selectorBits.find({conn.source.fullPath(), conn.dest.fullPath()});
            if (selectors != data.graph.selectorBits.end()) {
                out << "      \"selector_bits\": [";
                bool first = true;
                for (const auto& [bit, ranges] : selectors->second) {
                    out << (first ? "{" : ", {");
                    if (bit)
                        out << "\"source_bit\": " << *bit << ", ";
                    writeBitRanges(out, ranges, "dest_bits");
                    out << '}';
                    first = false;
                }
                out << "],\n";
            }
        }
        if (const auto& narrowing = conn.narrowing)
            out << fmt::format("      \"narrowing\": {{\"net\": \"{}\", \"width\": {}, \"cast\": {}}},\n",
                               escapeJson(narrowing->net), narrowing->width, narrowing->cast);
        out << fmt::format("      \"status\": \"{}\"\n", escapeJson(status));
        out << "    }";
        if (i + 1 < data.graph.connections.size()) out << ",";
        out << "\n";
    }
    out << "  ],\n";
    out << "  \"bit_flow_gaps\": [\n";
    for (size_t i = 0; i < data.graph.bitFlowGaps.size(); ++i) {
        const auto& gap = data.graph.bitFlowGaps[i];
        out << "    {\n";
        out << fmt::format("      \"scope\": \"{}\",\n", escapeJson(gap.scopePath));
        out << fmt::format("      \"reason\": \"{}\",\n", escapeJson(gap.reason));
        out << fmt::format("      \"lhs_width\": {},\n", gap.lhsWidth);
        out << fmt::format("      \"rhs_width\": {}", gap.rhsWidth);
        if (data.sourceManager && gap.location.valid()) {
            const auto& manager = *data.sourceManager;
            const std::string filename(manager.getFileName(gap.location));
            if (!filename.empty())
                out << fmt::format(",\n      \"file\": \"{}\"", escapeJson(commoncli::reportPath(filename)));
            out << fmt::format(",\n      \"line\": {}", manager.getLineNumber(gap.location));
        }
        out << "\n    }";
        if (i + 1 < data.graph.bitFlowGaps.size())
            out << ",";
        out << "\n";
    }
    out << (data.diff ? "  ],\n" : "  ]\n");
    if (data.diff)
        writeDiff(out, *data.diff);
    out << "}\n";
}

} // namespace connect
