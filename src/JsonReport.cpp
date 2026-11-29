#include "JsonReport.h"
#include <slang/text/SourceManager.h>
#include <filesystem>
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

} // anonymous namespace

void JsonReportGenerator::generate(const ReportData& data, std::ostream& out) const {
    int totalConnections = static_cast<int>(data.graph.connections.size());

    out << "{\n";
    out << fmt::format("  \"version\": \"1.0\",\n");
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

    // Issues
    out << "  \"issues\": [\n";
    for (size_t i = 0; i < data.active.size(); ++i) {
        const auto& issue = data.active[i];
        out << "    {\n";
        out << fmt::format("      \"type\": \"{}\",\n", Issue::typeToString(issue.type));
        out << fmt::format("      \"severity\": \"{}\",\n", Issue::severityToString(issue.severity));
        if (!issue.ruleId.empty())
            out << fmt::format("      \"rule_id\": \"{}\",\n", escapeJson(issue.ruleId));
        out << fmt::format("      \"port\": \"{}\",\n", escapeJson(issue.port.fullPath()));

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
        uint32_t line = issue.lineNumber;
        uint32_t column = issue.columnNumber;
        // An explicit issue line can originate from a different syntax node;
        // do not pair it with the port declaration's filename.
        if (!issue.file.empty())
            out << fmt::format(",\n      \"file\": \"{}\"", escapeJson(issue.file));
        if (data.sourceManager && issue.port.location.valid() && issue.lineNumber == 0) {
            const auto& manager = *data.sourceManager;
            const std::string filename(manager.getFileName(issue.port.location));
            if (!filename.empty()) {
                namespace fs = std::filesystem;
                std::error_code ec;
                const auto relative = fs::relative(filename, fs::current_path(), ec);
                const auto path = !ec && !relative.empty() ? relative.generic_string() : filename;
                out << fmt::format(",\n      \"file\": \"{}\"", escapeJson(path));
            }
            if (line == 0)
                line = static_cast<uint32_t>(manager.getLineNumber(issue.port.location));
            if (column == 0)
                column = static_cast<uint32_t>(manager.getColumnNumber(issue.port.location));
        }
        // Emit explicit line/column when the upstream observation
        // carries them, so JSON consumers can jump to source without
        // regex-parsing the detail string.
        if (line != 0)
            out << fmt::format(",\n      \"line\": {}", line);
        if (column != 0)
            out << fmt::format(",\n      \"column\": {}", column);
        out << "\n";
        out << "    }";
        if (i + 1 < data.active.size()) out << ",";
        out << "\n";
    }
    out << "  ],\n";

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
            out << fmt::format("        \"port\": \"{}\",\n", escapeJson(r.issue.port.fullPath()));
            out << fmt::format("        \"reason\": \"{}\"\n", escapeJson(r.reason));
            out << "      }";
            if (i + 1 < analysis.risks.size()) out << ",";
            out << "\n";
        }
        out << "    ]\n";

        out << "  },\n";
    }

    // Build issue status lookup: O(I) build, O(1) per connection
    std::unordered_map<std::string, std::string> issueStatusMap;
    for (const auto& issue : data.active) {
        if (issue.connection.has_value()) {
            const auto& ic = issue.connection.value();
            auto key = ic.source.fullPath() + "|" + ic.dest.fullPath();
            issueStatusMap.emplace(key, Issue::typeToString(issue.type)); // first-hit wins
        }
    }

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
            if (!filename.empty()) {
                namespace fs = std::filesystem;
                std::error_code ec;
                const auto relative = fs::relative(filename, fs::current_path(), ec);
                const auto path = !ec && !relative.empty() ? relative.generic_string() : filename;
                out << fmt::format(",\n      \"file\": \"{}\"", escapeJson(path));
            }
            out << fmt::format(",\n      \"line\": {}", manager.getLineNumber(gap.location));
        }
        out << "\n    }";
        if (i + 1 < data.graph.bitFlowGaps.size())
            out << ",";
        out << "\n";
    }
    out << "  ]\n";
    out << "}\n";
}

} // namespace connect
