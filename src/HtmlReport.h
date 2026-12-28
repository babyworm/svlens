#pragma once
#include "ReportGenerator.h"
namespace connect {
class HtmlReportGenerator : public IReportGenerator {
    bool resultsFirst_ = false;

public:
    HtmlReportGenerator() = default;
    explicit HtmlReportGenerator(bool resultsFirst) : resultsFirst_(resultsFirst) {}
    void generate(const ReportData& data, std::ostream& out) const override;
};
} // namespace connect
