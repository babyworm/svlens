#include <catch2/catch_test_macros.hpp>

#include "ContinuousAssignment.h"
#include "TestUtils.h"

#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <slang/ast/types/Type.h>

#include <string>

namespace {

const slang::ast::Symbol& member(slang::ast::Compilation& compilation, std::string_view name) {
    const auto* top = compilation.getRoot().topInstances[0];
    const auto* symbol = top->body.find(name);
    REQUIRE(symbol);
    return *symbol;
}

} // namespace

TEST_CASE("ContinuousAssignment: net declarations drive continuously, variable initializers do not", "[assign][net]") {
    auto result = testutils::compileFile("sv/net_decl_assignment.sv");
    REQUIRE(result);
    auto& compilation = *result.compilation;

    const auto& copied = member(compilation, "copied");
    const auto* assignment = svlens::continuousAssignment(copied);
    REQUIRE(assignment);
    REQUIRE(assignment->left().kind == slang::ast::ExpressionKind::NamedValue);
    CHECK(&assignment->left().as<slang::ast::NamedValueExpression>().symbol == &copied);
    CHECK(assignment->right().kind == slang::ast::ExpressionKind::NamedValue);
    CHECK(assignment->type->getBitWidth() == 8);
    CHECK_FALSE(assignment->isLValueArg());
    CHECK_FALSE(assignment->isCompound());
    CHECK(assignment->timingControl == nullptr);

    CHECK(svlens::continuousAssignment(member(compilation, "snapshot")) == nullptr);
    CHECK(svlens::continuousAssignment(member(compilation, "raw")) == nullptr);
}

TEST_CASE("ContinuousAssignment: cache builds each net declaration assignment once", "[assign][net]") {
    auto result = testutils::compileFile("sv/net_decl_assignment.sv");
    REQUIRE(result);
    const auto& low = member(*result.compilation, "low");

    svlens::ContinuousAssignmentCache cache;
    const auto* first = cache(low);
    REQUIRE(first);
    CHECK(cache(low) == first);
    CHECK(cache(member(*result.compilation, "snapshot")) == nullptr);
}
