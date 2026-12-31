#pragma once

#include <slang/text/SourceLocation.h>
#include <ostream>
#include <unordered_set>
#include <vector>

namespace slang {
class SourceManager;
}

// The SourceManager owns the analyzed buffers and must outlive this collector.
class RtlContext {
public:
    explicit RtlContext(const slang::SourceManager* manager) : manager_(manager) {}
    void add(slang::SourceLocation location);
    void write(std::ostream& out) const;
    void writeScript(std::ostream& out) const {
        out << R"(<script id="rtl-data" type="application/json">)";
        write(out);
        out << "</script>";
    }

private:
    const slang::SourceManager* manager_;
    std::unordered_set<slang::SourceLocation> seen_;
    std::vector<slang::SourceLocation> sites_;
    bool truncated_ = false;
};
