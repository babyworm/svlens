#pragma once

#include <slang/ast/Expression.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace slang::ast {
class ProceduralBlockSymbol;
class RootSymbol;
} // namespace slang::ast

namespace connect {

// Driver identities refer to a single elaborated design, including generate instances.
class InputDrivers {
public:
    void collect(const slang::ast::InstanceSymbol& top);
    void collect(const slang::ast::RootSymbol& root);
    const slang::ast::ValueSymbol* floatingSource(const slang::ast::Expression& actual) const;

    // Whole and partial writes, including opaque procedural writes. A proof
    // must account for every one before substituting a whole-signal equation.
    std::span<const slang::ast::Expression* const> writes(const slang::ast::ValueSymbol& symbol) const;

    bool mayBackdrive(const slang::ast::ValueSymbol& symbol) const { return backdriven_.contains(&symbol); }
    bool writtenOnlyBy(const slang::ast::ValueSymbol& symbol, const slang::ast::ProceduralBlockSymbol& process) const;

    // Only lanes exclusively driven by this instance can witness its member endpoint.
    std::vector<bool> ownedMemberBits(const slang::ast::ValueSymbol& symbol,
                                      const slang::ast::InstanceBodySymbol& owner) const;

private:
    void collectScope(const slang::ast::Symbol& scope);
    std::unordered_set<const slang::ast::ValueSymbol*> backdriven_;

    struct MemberWrite {
        const slang::ast::InstanceBodySymbol* owner;
        size_t first, last;
    };
    std::unordered_map<const slang::ast::ValueSymbol*, std::vector<MemberWrite>> memberWrites_;
    struct Writes {
        std::vector<const slang::ast::Expression*> sites;
        const slang::ast::ProceduralBlockSymbol* process = nullptr;
    };
    std::unordered_map<const slang::ast::ValueSymbol*, Writes> writes_;
};

} // namespace connect
