#include "HtmlReport.h"
#include "JsonReport.h"
#include "CommonCli.h"
#include "JsonUtils.h"
#include "html_template.h"
#include <slang/text/SourceManager.h>
#include <array>
#include <map>
#include <set>
#include <string_view>
#include <string>

namespace connect {

namespace {

std::string escapeHtml(const std::string& s) {
    std::string result;
    result.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&':  result += "&amp;"; break;
            case '<':  result += "&lt;"; break;
            case '>':  result += "&gt;"; break;
            case '"':  result += "&quot;"; break;
            case '\'': result += "&#39;"; break;
            default:   result += c;
        }
    }
    return result;
}

const char* direction(slang::ast::ArgumentDirection value) {
    using D = slang::ast::ArgumentDirection;
    switch (value) {
    case D::In:
        return "input";
    case D::Out:
        return "output";
    case D::InOut:
        return "inout";
    case D::Ref:
        return "ref";
    }
    return "unknown";
}

// The ordinary JSON already carries peer connections, status and bit ranges.
// Export only the additional evidence needed to continue at either end.
void writeNetwork(std::ostream& out, const ReportData& data) {
    using D = slang::ast::ArgumentDirection;
    using svlens::jsonStr;
    const auto& graph = data.graph;
    // Keep traversal stable, and never reconstruct the removed ports of a
    // filtered graph from the original dependency summaries.
    std::map<std::string, const PortInfo*> nodes;
    for (const auto& port : graph.allPorts)
        nodes.emplace(port.fullPath(), &port);
    for (const auto& [path, net] : graph.pathBindings)
        if (nodes.contains(path) && !net.empty())
            nodes.emplace(net, nullptr);

    const auto site = [&](slang::SourceLocation loc, bool binding) {
        if (!data.sourceManager || !loc.valid())
            return;
        const auto& sm = *data.sourceManager;
        const std::string filename(sm.getFileName(loc));
        if (filename.empty())
            return;
        out << (binding ? ",\"binding\":{" : ",") << "\"file\":" << jsonStr(commoncli::reportPath(filename))
            << ",\"line\":" << sm.getLineNumber(loc) << ",\"column\":" << sm.getColumnNumber(loc);
        if (binding)
            out << '}';
    };
    out << "{\"nodes\":[";
    bool first = true;
    for (const auto& [name, port] : nodes) {
        if (!first)
            out << ',';
        first = false;
        out << "{\"name\":" << jsonStr(name);
        if (port) {
            out << ",\"direction\":\"" << direction(port->direction) << "\",\"width\":" << port->width;
            site(port->location, false);
            site(port->binding, true);
        } else
            out << ",\"direction\":\"net\"";
        out << '}';
    }

    out << "],\"edges\":[";
    first = true;
    const auto edge = [&](const std::string& from, const std::string& to, const char* kind,
                          std::optional<BitRange> input = {}, std::optional<BitRange> output = {}, size_t routes = 0) {
        if (!first)
            out << ',';
        first = false;
        out << "{\"source\":" << jsonStr(from) << ",\"dest\":" << jsonStr(to) << ",\"kind\":\"" << kind << "\"";
        if (routes > 1)
            out << ",\"route_count\":" << routes;
        if (input)
            out << ",\"source_bits\":{\"low\":" << input->low << ",\"high\":" << input->high << '}';
        if (output)
            out << ",\"dest_bits\":{\"low\":" << output->low << ",\"high\":" << output->high << '}';
        out << '}';
    };
    for (const auto& [name, port] : nodes) {
        if (!port)
            continue;
        if (auto it = graph.pathBindings.find(name); it != graph.pathBindings.end() && !it->second.empty()) {
            if (port->direction == D::In)
                edge(it->second, name, "binding");
            else if (port->direction == D::Out)
                edge(name, it->second, "binding");
        }
    }

    // Never expand a missing dependency summary into an all-to-all guess.
    // Keep non-identity routes (including registered captures) distinct from copies.
    size_t remaining = 250000;
    bool truncated = false;
    for (const auto& [name, port] : nodes) {
        const auto deps = port ? graph.portDependencies.find(port->instancePath) : graph.portDependencies.end();
        const auto assignment = graph.pathAssignments.find(name);
        if (assignment != graph.pathAssignments.end() && nodes.contains(assignment->second) &&
            (deps == graph.portDependencies.end() || !deps->second.copies.contains(port->portName))) {
            edge(assignment->second, name, "assignment");
            continue;
        }
        if (!port || port->direction != D::Out || deps == graph.portDependencies.end())
            continue;
        const auto& known = deps->second;
        const auto& output = port->portName;
        const auto set = known.outputs.find(output);
        if (set == known.outputs.end())
            continue;
        auto input = [&](const std::string& pin) { return port->instancePath + "." + pin; };
        if (const auto copy = known.copies.find(output); copy != known.copies.end()) {
            auto source = input(copy->second.input);
            if (nodes.contains(source))
                edge(source, name, "copy", copy->second.inputBits, BitRange{0, int64_t(port->width) - 1});
            continue;
        }
        if (truncated)
            continue;
        // A dependency set is compact even for a very wide mux. Limit its
        // expansion into browser objects, independently of exact wiring.
        std::vector<const std::string*> inputs(known.inputBit.size() + 1);
        for (const auto& [pin, bit] : known.inputBit)
            inputs.at(bit) = &pin;
        auto dependency = [&](size_t bit, std::optional<BitRange> from = {}, std::optional<BitRange> to = {},
                              size_t routes = 0) {
            if (!inputs.at(bit))
                return;
            auto source = input(*inputs[bit]);
            if (!nodes.contains(source))
                return;
            if (remaining == 0) {
                truncated = true;
                return;
            }
            --remaining;
            edge(source, name, "dependency", from, to, routes);
        };
        if (const auto route = known.routes.find(output); route != known.routes.end()) {
            // Reconverging paths can repeat a bit mapping thousands of
            // times. Display each neighbour once. Only show a bit interval
            // when every distinct mapping for the pair agrees on it.
            std::map<size_t, std::set<std::array<int64_t, 4>>> pairs;
            for (const auto& r : route->second)
                pairs[r.inputBit].insert({r.input.low, r.input.high, r.output.low, r.output.high});
            for (const auto& [bit, mappings] : pairs) {
                const auto common = [&](size_t i) -> std::optional<BitRange> {
                    const auto& first = *mappings.begin();
                    for (const auto& m : mappings)
                        if (m[i] != first[i] || m[i + 1] != first[i + 1])
                            return {};
                    return BitRange{first[i], first[i + 1]};
                };
                dependency(bit, common(0), common(2), mappings.size());
            }
        } else {
            for (size_t bit = 1; bit < inputs.size() && !truncated; ++bit)
                if (PortDependencies::has(set->second, bit))
                    dependency(bit);
        }
    }
    out << "],\"truncated\":" << (truncated ? "true" : "false") << "}";
}

} // anonymous namespace

void HtmlReportGenerator::generate(const ReportData& data, std::ostream& out) const {
    // Stream both payloads once. Template markers inside design names are
    // data. Both JSON writers escape '<' in strings inside script elements.
    std::string_view html(HTML_TEMPLATE);
    while (!html.empty()) {
        const size_t pos = html.find("{{");
        out << html.substr(0, pos);
        if (pos == html.npos)
            break;
        html.remove_prefix(pos);
        if (html.starts_with("{{NETWORK_DATA}}")) {
            writeNetwork(out, data);
        } else if (html.starts_with("{{JSON_DATA}}")) {
            JsonReportGenerator{}.generate(data, out);
        } else if (html.starts_with("{{INITIAL_VIEW}}")) {
            out << (resultsFirst_ ? "results" : "network");
        } else if (html.starts_with("{{TOP_MODULE}}")) {
            out << escapeHtml(data.topModule);
        } else {
            out << "{{";
            html.remove_prefix(2);
            continue;
        }
        html.remove_prefix(html.find("}}") + 2);
    }
}

} // namespace connect
