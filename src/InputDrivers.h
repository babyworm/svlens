#pragma once

#include <slang/ast/Expression.h>
#include <unordered_map>
#include <vector>

namespace connect {

// Driver identities refer to a single elaborated design, including generate instances.
class InputDrivers {
public:
    void collect(const slang::ast::InstanceSymbol& top);
    const slang::ast::ValueSymbol* floatingSource(const slang::ast::Expression& actual) const;

    // Whole and partial writes, including opaque procedural writes. A proof
    // must account for every one before substituting a whole-signal equation.
    std::span<const slang::ast::Expression* const> writes(const slang::ast::ValueSymbol& symbol) const;

private:
    std::unordered_map<const slang::ast::ValueSymbol*, std::vector<const slang::ast::Expression*>> writes_;
};

} // namespace connect
