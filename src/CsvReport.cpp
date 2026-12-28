#include "CsvReport.h"
#include "JsonReport.h"
#include <fmt/format.h>

namespace connect {

void CsvReportGenerator::generate(const ReportData& data, std::ostream& out) const {
    out << "Source,Dest,Width_Src,Width_Dst,Type_Src,Type_Dst,Status\n";

    const auto statuses = connectionStatusMap(data.active);
    for (const auto& conn : data.graph.connections) {
        const auto it = statuses.find(conn.source.fullPath() + "|" + conn.dest.fullPath());
        const auto status = it == statuses.end() ? "OK" : it->second;

        std::string srcType = conn.source.isSigned ? "signed" : "unsigned";
        std::string dstType = conn.dest.isSigned ? "signed" : "unsigned";

        out << fmt::format("{},{},{},{},{},{},{}\n",
            conn.source.fullPath(),
            conn.dest.fullPath(),
            conn.source.width,
            conn.dest.width,
            srcType,
            dstType,
            status);
    }
}

} // namespace connect
