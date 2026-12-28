#pragma once

#include <yaml-cpp/yaml.h>

#include <charconv>
#include <cstdint>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace sv_cdccheck {

struct DeliveryContract {
    std::string name;
    std::string source_clock, dest_clock;
    std::string accept, sent, take, received;
    std::string reset;
    bool reset_active = false;
    bool periodic = false;
    std::string progress_allow, return_ready, source_offer;
    uint32_t progress_source_edges = 0, progress_dest_edges = 0;
    // Keep each field site even when two roles bind the same signal.
    struct Binding {
        std::string key, value;
        int line;
    };
    std::string filename;
    std::vector<Binding> bindings;
};

inline std::vector<DeliveryContract> readDeliveryContracts(const std::string& filename) {
    std::ifstream input(filename);
    if (!input)
        throw std::runtime_error("cannot open file");
    std::vector<YAML::Node> documents;
    try {
        documents = YAML::LoadAll(input);
    } catch (const YAML::Exception& e) {
        throw std::runtime_error("invalid YAML at line " + std::to_string(e.mark.line + 1) + ": " + e.msg);
    }
    if (input.bad())
        throw std::runtime_error("cannot read file");
    if (documents.size() != 1)
        throw std::runtime_error("expected a single YAML document with a 'transfers' list");
    // yaml-cpp also presents explicitly tagged nulls as scalar text.
    const auto text = [](const YAML::Node& node) {
        return node.IsScalar() && (node.Tag() == "?" || node.Tag() == "!" || node.Tag() == "tag:yaml.org,2002:str");
    };
    const auto& root = documents.front();
    if (!root.IsMap() || root.size() != 1 || !text(root.begin()->first) || !root["transfers"])
        throw std::runtime_error("expected 'transfers' as the only top-level key");
    const auto entries = root["transfers"];
    if (!entries.IsSequence() || entries.size() == 0)
        throw std::runtime_error("'transfers' must be a non-empty list");

    std::vector<DeliveryContract> contracts;
    std::set<std::string> names;
    for (const auto& entry : entries) {
        const auto context = "transfer #" + std::to_string(contracts.size() + 1) + ": ";
        if (!entry.IsMap())
            throw std::runtime_error(context + "expected a mapping");
        DeliveryContract c;
        c.filename = filename;
        std::string active, model, sourceEdges, destEdges;
        const std::map<std::string, std::string*> fields{{"name", &c.name},
                                                         {"source_clock", &c.source_clock},
                                                         {"dest_clock", &c.dest_clock},
                                                         {"accept", &c.accept},
                                                         {"sent", &c.sent},
                                                         {"take", &c.take},
                                                         {"received", &c.received},
                                                         {"reset", &c.reset},
                                                         {"reset_active", &active},
                                                         {"clock_model", &model},
                                                         {"return_ready", &c.return_ready},
                                                         {"source_offer", &c.source_offer},
                                                         {"progress_allow", &c.progress_allow},
                                                         {"progress_source_edges", &sourceEdges},
                                                         {"progress_dest_edges", &destEdges}};
        for (const auto& field : entry) {
            if (!text(field.first))
                throw std::runtime_error(context + "expected a string key");
            const auto& key = field.first.Scalar();
            const auto it = fields.find(key);
            if (it == fields.end())
                throw std::runtime_error(context + "unknown key '" + key + "'");
            auto& value = *it->second;
            if (!value.empty())
                throw std::runtime_error(context + "duplicate key '" + key + "'");
            const bool number = key == "reset_active" || key == "progress_source_edges" || key == "progress_dest_edges";
            if (text(field.second) ||
                (number && field.second.IsScalar() && field.second.Tag() == "tag:yaml.org,2002:int"))
                value = field.second.Scalar();
            if (value.empty() || value.front() == ' ' || value.back() == ' ' ||
                value.find_first_of("\t\r\n") != std::string::npos || value.find('\0') != std::string::npos)
                throw std::runtime_error(context + "'" + key +
                                         "' requires a non-empty single-line scalar without padding");
            if (!number && key != "name" && key != "clock_model")
                c.bindings.push_back({key, value, field.first.Mark().line + 1});
        }
        const bool progress = !c.progress_allow.empty() || !sourceEdges.empty() || !destEdges.empty();
        if (!c.source_offer.empty() && c.return_ready.empty())
            throw std::runtime_error(context + "'source_offer' requires 'return_ready'");
        for (const auto& [key, value] : fields)
            if (value->empty() && key != "return_ready" && key != "source_offer" &&
                (progress || !key.starts_with("progress_")))
                throw std::runtime_error(context + "missing key '" + key + "'");
        if (progress) {
            const auto count = [&](const std::string& key, const std::string& raw) {
                uint32_t n = 0;
                const auto end = raw.data() + raw.size();
                const auto [ptr, ec] = std::from_chars(raw.data(), end, n);
                if (ec != std::errc{} || ptr != end || !n)
                    throw std::runtime_error(context + "'" + key + "' must be a positive 32-bit integer");
                return n;
            };
            c.progress_source_edges = count("progress_source_edges", sourceEdges);
            c.progress_dest_edges = count("progress_dest_edges", destEdges);
        }
        if (!names.insert(c.name).second)
            throw std::runtime_error(context + "duplicate name '" + c.name + "'");
        if (active != "0" && active != "1")
            throw std::runtime_error(context + "'reset_active' must be 0 or 1");
        if (model != "free" && model != "periodic")
            throw std::runtime_error(context + "'clock_model' must be 'free' or 'periodic'");
        c.reset_active = active == "1";
        c.periodic = model == "periodic";
        contracts.push_back(std::move(c));
    }
    return contracts;
}

} // namespace sv_cdccheck
