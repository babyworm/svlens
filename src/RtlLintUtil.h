#pragma once

// Shared bit-level helpers for svlens lint rules (see RtlLint.cpp).

#include <slang/ast/Expression.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/SubroutineSymbols.h>
#include <slang/ast/symbols/ValueSymbol.h>

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace connect::lintutil {

// Ordinal bits [lo, hi] (0 = LSB of the symbol's bitstream) of one symbol.
struct Slice {
    const slang::ast::ValueSymbol* sym = nullptr;
    uint32_t lo = 0;
    uint32_t hi = 0;
    uint32_t width() const { return hi - lo + 1; }
};

// A source bit range feeding result bits [offset, offset + width).
struct SourcePart {
    Slice src;
    uint32_t offset = 0;
    uint32_t width = 0;
    bool positional = false; // result bit k reads src bit (k - offset)
};

struct TargetPart {
    Slice dst;
    uint32_t offset = 0;
};

struct SubroutineSummary {
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> reads; // per formal
    bool computing = false;
};

// Enables per-subroutine argument summaries for collectAllRefs() calls made
// while it is alive. Summaries die with the scope, never with a compilation.
class SummaryScope {
public:
    SummaryScope();
    ~SummaryScope();
    SummaryScope(const SummaryScope&) = delete;
    SummaryScope& operator=(const SummaryScope&) = delete;

private:
    std::unordered_map<const slang::ast::SubroutineSymbol*, SubroutineSummary> summaries_;
    std::unordered_map<const slang::ast::SubroutineSymbol*, SubroutineSummary>* previous_;
};

enum class BlockKind { Combinational, Clocked, Other };

uint32_t bitstreamWidth(const slang::ast::Type& type);
Slice wholeSlice(const slang::ast::ValueSymbol& symbol);
std::optional<int64_t> constantInt(const slang::ast::Expression& expr);
// Bits named by an lvalue/rvalue reference; non-constant selects widen.
std::optional<Slice> resolveSlice(const slang::ast::Expression& expr);
bool isConstantExpr(const slang::ast::Expression& expr);
// All bits an expression reads (constant select chains keep their slice).
void collectAllRefs(const slang::ast::Expression& expr, std::vector<Slice>& refs);
// Bits read by non-constant selector/index expressions of a reference.
void collectSelectorRefs(const slang::ast::Expression& expr, std::vector<Slice>& refs);
void flattenSources(const slang::ast::Expression& expr, uint32_t offset, uint32_t resultWidth, bool positional,
                    std::vector<SourcePart>& out);
void flattenTargets(const slang::ast::Expression& expr, uint32_t offset, std::vector<TargetPart>& out,
                    std::vector<Slice>& controls);
bool isLocalVariable(const slang::ast::ValueSymbol& symbol);
bool containsHighZ(const slang::ast::Expression& expr);
BlockKind classify(const slang::ast::ProceduralBlockSymbol& block);

} // namespace connect::lintutil
