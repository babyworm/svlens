#include "ContinuousAssignment.h"

#include <slang/ast/Compilation.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>

namespace svlens {

const slang::ast::AssignmentExpression* continuousAssignment(const slang::ast::Symbol& member) {
    using namespace slang::ast;
    if (member.kind == SymbolKind::ContinuousAssign) {
        const auto& assignment = member.as<ContinuousAssignSymbol>().getAssignment();
        return assignment.kind == ExpressionKind::Assignment ? &assignment.as<AssignmentExpression>() : nullptr;
    }
    if (member.kind != SymbolKind::Net)
        return nullptr;

    const auto& net = member.as<NetSymbol>();
    const auto* initializer = net.getInitializer();
    const auto* scope = net.getParentScope();
    if (!initializer || initializer->bad() || !scope)
        return nullptr;

    // The initializer is already bound against the net type, like the
    // right-hand side of the equivalent `assign`. The assignment only reads
    // its operands, so exposing the bound expression as non-const is safe.
    // Consumers use only range starts; keep the end in the net's own buffer.
    const auto end = initializer->sourceRange.end();
    const slang::SourceRange range{net.location, end.buffer() == net.location.buffer() ? end : net.location};
    auto& compilation = scope->getCompilation();
    auto& target = *compilation.emplace<NamedValueExpression>(net, slang::SourceRange{net.location, net.location});
    return compilation.emplace<AssignmentExpression>(std::nullopt, /* nonBlocking */ false, net.getType(), target,
                                                     const_cast<Expression&>(*initializer),
                                                     /* timingControl */ nullptr, range);
}

const slang::ast::AssignmentExpression* ContinuousAssignmentCache::operator()(const slang::ast::Symbol& member) {
    // Only net declarations allocate; `assign` items return their own node.
    if (member.kind != slang::ast::SymbolKind::Net)
        return continuousAssignment(member);
    auto [entry, inserted] = nets_.try_emplace(&member, nullptr);
    if (inserted)
        entry->second = continuousAssignment(member);
    return entry->second;
}

} // namespace svlens
