#pragma once

#include <unordered_map>

namespace slang::ast {
class Expression;
class InstanceBodySymbol;
class Symbol;
} // namespace slang::ast

namespace sv_cdccheck {

using ContinuousDrivers = std::unordered_map<const slang::ast::Symbol*, const slang::ast::Expression*>;
ContinuousDrivers continuousDrivers(const slang::ast::InstanceBodySymbol& body);
const slang::ast::Expression* driverOf(const slang::ast::Symbol& symbol, const ContinuousDrivers& drivers);

} // namespace sv_cdccheck
