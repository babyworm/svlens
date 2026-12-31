#pragma once
#include "ReportGenerator.h"
namespace connect {
class NetworkReportGenerator : public IReportGenerator {
public:
    void generate(const ReportData& data, std::ostream& out) const override;
};

class HtmlReportGenerator : public IReportGenerator {
    bool resultsFirst_ = false;
    bool rtlContext_ = false;

public:
    HtmlReportGenerator() = default;
    explicit HtmlReportGenerator(bool resultsFirst, bool rtlContext = false)
        : resultsFirst_(resultsFirst), rtlContext_(rtlContext) {}
    void generate(const ReportData& data, std::ostream& out) const override;
};
} // namespace connect
