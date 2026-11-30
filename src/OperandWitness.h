#pragma once

#include "InputDrivers.h"
#include <memory>
#include <unordered_set>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/symbols/PortSymbols.h>

namespace connect {

// Prove computed endpoints with typed four-state replay or two-state local
// cofactors. Elaborated storage identities preserve reconvergent producers.
class OperandWitness {
public:
    using Symbol = slang::ast::ValueSymbol;
    using Expr = slang::ast::Expression;

    void primaryInputs(const slang::ast::InstanceSymbol& top);
    void assignment(const slang::ast::AssignmentExpression& assign);
    void procedure(const slang::ast::ProceduralBlockSymbol& block);
    void port(const slang::ast::PortSymbol& port, const Expr& actual, const std::string& path);
    void member(const Symbol& symbol, const std::string& path, const slang::ast::InstanceBodySymbol* writer = nullptr);
    bool proves(const std::string& source, const std::string& dest, const InputDrivers& drivers) const;

private:
    struct Equation {
        const Expr* target;
        const Expr* rhs;
        const Symbol* copy;
        const Expr* clock = nullptr;
        bool rising = true;
        const Expr* writeSite = nullptr; // complete lvalue, including concatenations
        size_t copyOffset = 0;
    };
    struct Endpoint {
        const Symbol* symbol;
        const slang::ast::InstanceBodySymbol* writer;
    };
    std::unordered_map<const Symbol*, std::vector<Equation>> equations_;
    std::unordered_set<const Symbol*> inputs_;
    std::unordered_map<std::string, Endpoint> endpoints_;
    std::unordered_map<const Symbol*, const slang::ast::ProceduralBlockSymbol*> blocks_;
    std::unordered_set<const Expr*> proceduralWrites_;
    std::unordered_set<const Symbol*> outputPins_;
    static const Symbol* wholeValue(const Expr& expr);
    static const Symbol* storage(const Expr& expr);
    static size_t storageWidth(const slang::ast::Type& type);
    static bool supported(const slang::ast::Type& type);
    bool localWitness(const Symbol& source, const Symbol& dest, const InputDrivers& drivers,
                      const std::vector<bool>& owned) const;
    struct LocalProof;
    mutable std::shared_ptr<LocalProof> local_[2];
    struct Cone;
};

} // namespace connect
