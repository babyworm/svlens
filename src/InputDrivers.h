#pragma once

#include <slang/ast/Expression.h>
#include <unordered_set>

namespace connect {

// Driver identities refer to a single elaborated design, including generate instances.
class InputDrivers {
public:
    void collect(const slang::ast::InstanceSymbol& top);
    const slang::ast::ValueSymbol* floatingSource(const slang::ast::Expression& actual) const;

private:
    std::unordered_set<const slang::ast::ValueSymbol*> writes_;
};

} // namespace connect
