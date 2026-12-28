#include "RtlContext.h"

#include <catch2/catch_test_macros.hpp>
#include <slang/text/SourceManager.h>
#include <sstream>

namespace {
std::string snapshot(const RtlContext& context) {
    std::ostringstream out;
    context.write(out);
    return out.str();
}
} // namespace

TEST_CASE("RTL context uses the analyzed buffer, deduplicates adjacent windows and preserves line numbers") {
    slang::SourceManager sm;
    const auto file =
        sm.assignText("design/snapshot.sv", "skip\r\na\r\nb\r\n\r\ncenter\r\nnext\r\nc\r\nd\r\ne\r\nskip");
    RtlContext context(&sm);
    context.add({file.id, file.data.find("next")});
    for (int i = 0; i < 100; ++i)
        context.add({file.id, file.data.find("center") + 2});
    CHECK(snapshot(context) == R"({"lines":[["design/snapshot.sv",2,"a"],["design/snapshot.sv",3,"b"],)"
                               R"(["design/snapshot.sv",4,""],["design/snapshot.sv",5,"center"],)"
                               R"(["design/snapshot.sv",6,"next"],["design/snapshot.sv",7,"c"],)"
                               R"(["design/snapshot.sv",8,"d"],["design/snapshot.sv",9,"e"]],"truncated":false})");
}

TEST_CASE("RTL context escapes inline HTML and JSON and leaves unrelated buffers out") {
    slang::SourceManager sm;
    sm.assignText("private.sv", "not selected");
    const auto file = sm.assignText("top.sv", "// </script> & \" \\ \x01\n\tlogic data;");
    RtlContext context(&sm);
    context.add({file.id, 0});
    std::ostringstream out;
    context.writeScript(out);
    CHECK(out.str() == R"(<script id="rtl-data" type="application/json">{"lines":[)"
                       R"(["top.sv",1,"// \u003c/script> & \" \\ \u0001"],)"
                       R"(["top.sv",2,"\tlogic data;"]],"truncated":false}</script>)");
}

TEST_CASE("RTL context uses a macro's expansion site rather than its definition") {
    slang::SourceManager sm;
    const auto definition = sm.assignText("defs.svh", "macro definition");
    const auto call = sm.assignText("call.sv", "macro call");
    const auto loc = sm.createExpansionLoc({definition.id, 0}, {{call.id, 0}, {call.id, 5}}, false);
    RtlContext context(&sm);
    context.add(loc);
    CHECK(snapshot(context) == R"({"lines":[["call.sv",1,"macro call"]],"truncated":false})");
}

TEST_CASE("RTL context cannot attribute conflicting line directives to one reported line") {
    slang::SourceManager sm;
    RtlContext context(&sm);
    for (const auto file : {"a.sv", "b.sv"}) {
        const auto buf = sm.assignText(file, std::string("mapping\n") + file);
        sm.addLineDirective({buf.id, 0}, 100, "mapped.sv", 0);
        context.add({buf.id, buf.data.find(file)});
    }
    const auto result = snapshot(context);
    CHECK(result.find("a.sv") == std::string::npos);
    CHECK(result.find("b.sv") == std::string::npos);
    CHECK(result.find(R"("truncated":true)") != std::string::npos);
}

TEST_CASE("RTL context handles unavailable locations and does not fabricate partial lines") {
    CHECK(snapshot(RtlContext(nullptr)) == R"({"lines":[],"truncated":false})");
    slang::SourceManager sm;
    RtlContext context(&sm);
    context.add({});
    CHECK(snapshot(context) == R"({"lines":[],"truncated":false})");
    const auto file = sm.assignText("wide.sv", "first\n" + std::string(4097, 'x') + "\nlast\n");
    context.add({file.id, 1});
    CHECK(snapshot(context) == R"({"lines":[["wide.sv",1,"first"],["wide.sv",3,"last"]],"truncated":true})");
}

TEST_CASE("RTL context omits an invalid UTF-8 line without corrupting nearby text") {
    slang::SourceManager sm;
    const auto file = sm.assignText("comments.sv", "// clock \xe2\x86\x92 data\n// \xff\nlogic data;");
    RtlContext context(&sm);
    context.add({file.id, 0});
    const auto result = snapshot(context);
    CHECK(result.find("\xff") == std::string::npos);
    CHECK(result.find("// clock \xe2\x86\x92 data") != std::string::npos);
    CHECK(result.find(R"("truncated":true)") != std::string::npos);
}

TEST_CASE("RTL context reserves space for diagnostics added before a large network") {
    slang::SourceManager sm;
    std::string data;
    for (int i = 0; i < 400; ++i)
        data += std::string(4096, '<') + '\n';
    const auto file = sm.assignText("wide.sv", data);
    const auto finding = sm.assignText("finding.sv", "logic warning;");
    RtlContext context(&sm);
    context.add({finding.id, 0});
    for (size_t i = 0; i < data.size(); i += 4097 * 6)
        context.add({file.id, i});
    const auto result = snapshot(context);
    CHECK(result.size() <= 8 * 1024 * 1024);
    CHECK(result.find(R"(["finding.sv",1,"logic warning;"])") != std::string::npos);
    CHECK(result.find(R"(["wide.sv",1,)") != std::string::npos);
    CHECK(result.ends_with(R"(],"truncated":true})"));
}
