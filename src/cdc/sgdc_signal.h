#pragma once

#include "bit_model.h"
#include "slang/ast/ASTContext.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/Lookup.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/ValueSymbol.h"
#include "slang/diagnostics/Diagnostics.h"

namespace sv_cdccheck::sgdc_detail {
using slang::ast::ValueSymbol;

// Look up the ValueSymbol and exact bit(s) named by a hierarchical SGDC path,
// including struct fields (a.b.field) and indexed elements (a.b[0]).
struct ResolvedSignal {
    const ValueSymbol* symbol = nullptr;
    Word bits;
    bool whole_scalar = false;
};

inline const ValueSymbol* lookupValueSymbol(slang::ast::Compilation& compilation, const std::string& candidate) {
    using namespace slang::ast;
    slang::Diagnostics ignored;
    LookupResult name;
    Lookup::name(compilation.tryParseName(candidate, ignored), ASTContext(compilation.getRoot(), LookupLocation::max),
                 LookupFlags::AllowUnnamedGenerate, name);
    if (!name.found)
        return nullptr;
    if (const auto* val = name.found->as_if<ValueSymbol>())
        return val;
    if (const auto* port = name.found->as_if<PortSymbol>())
        return port->internalSymbol ? port->internalSymbol->as_if<ValueSymbol>() : nullptr;
    return nullptr;
}

inline ResolvedSignal resolveSignalBits(BitModel& model, slang::ast::Compilation& compilation,
                                        const std::string& path) {
    const ValueSymbol* signal = lookupValueSymbol(compilation, path);
    for (std::string prefix = path; !signal;) {
        const auto pos = prefix.find_last_of(".[");
        if (pos == std::string::npos || pos == 0)
            break;
        prefix.resize(pos);
        signal = lookupValueSymbol(compilation, prefix);
    }
    if (!signal)
        return {};
    const auto word = model.value(*signal);
    const auto base = signal->getHierarchicalPath();
    Word named;
    for (uint32_t i = 0; i < word.size(); ++i) {
        const auto bitPath = base + BitModel::selectOf(*signal, i);
        if (bitPath == path || bitPath.starts_with(path + ".") || bitPath.starts_with(path + "["))
            named.push_back(word[i]);
    }
    const bool wholeScalar = word.size() == 1 && named.size() == 1 && base == path;
    return {signal, std::move(named), wholeScalar};
}

} // namespace sv_cdccheck::sgdc_detail
