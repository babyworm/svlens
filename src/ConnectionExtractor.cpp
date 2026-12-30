#include "ConnectionExtractor.h"
#include "PackedOperands.h"
#include "cdc/instance_members.h"
#include "cdc/packed_projection.h"
#include "sv-cdccheck/ast_utils.h"
#include "StyleSyntaxScanner.h"

#include <slang/ast/Expression.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/ParameterSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <slang/ast/symbols/SubroutineSymbols.h>
#include <slang/ast/expressions/CallExpression.h>
#include <slang/ast/expressions/LiteralExpressions.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/expressions/SelectExpressions.h>
#include <slang/ast/Statement.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/SemanticFacts.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/LoopStatements.h>
#include <slang/ast/statements/MiscStatements.h>
#include <slang/ast/types/AllTypes.h>
#include <slang/ast/types/Type.h>
#include <slang/ast/types/NetType.h>
#include <slang/ast/TimingControl.h>
#include <slang/ast/ASTVisitor.h>
#include <slang/syntax/AllSyntax.h>
#include <slang/parsing/TokenKind.h>
#include <slang/text/SourceManager.h>

#include <fmt/core.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <tuple>

namespace connect {

namespace {

void appendUnique(std::vector<std::string>& dest, const std::vector<std::string>& src) {
    for (const auto& value : src) {
        if (std::find(dest.begin(), dest.end(), value) == dest.end())
            dest.push_back(value);
    }
}

bool hasDynamicIndex(std::string_view key) {
    return key.find("[?]") != std::string_view::npos;
}

// Compare a dynamic selection with an existing bound net. A whole-array or
// whole-element key may end before later selectors; different fields and
// different constant indices cannot meet. The '?' marker comes only from
// resolveExpr's nonconstant element selector.
bool dynamicPathMayOverlap(std::string_view pattern, std::string_view bound) {
    size_t i = 0;
    size_t j = 0;
    while (i < pattern.size() && j < bound.size()) {
        if (pattern[i] == '[' && bound[j] == '[') {
            const auto patternEnd = pattern.find(']', i + 1);
            const auto boundEnd = bound.find(']', j + 1);
            if (patternEnd == std::string_view::npos || boundEnd == std::string_view::npos)
                return false;
            const auto patternIndex = pattern.substr(i + 1, patternEnd - i - 1);
            const auto boundIndex = bound.substr(j + 1, boundEnd - j - 1);
            if (patternIndex != "?" && patternIndex != boundIndex)
                return false;
            i = patternEnd + 1;
            j = boundEnd + 1;
        } else if (pattern[i] == bound[j]) {
            ++i;
            ++j;
        } else {
            return false;
        }
    }
    if (i == pattern.size() && j == bound.size())
        return true;
    if (i == pattern.size())
        return bound[j] == '[' || bound[j] == '.';
    return pattern[i] == '[' || pattern[i] == '.';
}

bool isConstantOnly(const slang::ast::Expression* expr) {
    if (!expr)
        return false;

    auto* constant = expr->getConstant();
    return constant && *constant;
}

bool isConstantZero(const slang::ast::Expression* expr) {
    if (!expr)
        return false;

    auto* constant = expr->getConstant();
    if (!constant || !*constant)
        return false;

    std::string text = constant->toString();
    text.erase(std::remove_if(text.begin(), text.end(),
                              [](unsigned char c) { return std::isspace(c) != 0; }),
               text.end());
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (text == "0" || text == "'0")
        return true;

    auto apostrophe = text.find('\'');
    if (apostrophe != std::string::npos) {
        auto base_pos = apostrophe + 1;
        if (base_pos < text.size() && std::isalpha(static_cast<unsigned char>(text[base_pos])))
            ++base_pos;
        if (base_pos >= text.size())
            return false;
        for (size_t i = base_pos; i < text.size(); ++i) {
            if (text[i] != '0')
                return false;
        }
        return true;
    }

    return false;
}

// A size cast inside a concatenation preserves the low ordinals of a named
// net. Other conversions still require the ordinary port-level fallback.
bool resizesNamedValue(const slang::ast::ConversionExpression& cast) {
    using namespace slang::ast;
    const auto& operand = cast.operand();
    return cast.conversionKind == ConversionKind::Explicit &&
           (operand.kind == ExpressionKind::NamedValue || operand.kind == ExpressionKind::HierarchicalValue) &&
           cast.type->isIntegral() && operand.type->isIntegral() &&
           cast.type->isFourState() == operand.type->isFourState() &&
           cast.type->isSigned() == operand.type->isSigned() && cast.type->getBitWidth() &&
           operand.type->getBitWidth() && cast.type->getBitWidth() != operand.type->getBitWidth() &&
           std::max(cast.type->getBitWidth(), operand.type->getBitWidth()) <= 4096;
}

bool hasNonIdentityConversion(const slang::ast::Expression& expr, bool allowPackedCast = false) {
    bool changesRepresentation = false;
    auto visitor = slang::ast::makeVisitor(
        [&](auto& self, const slang::ast::ConversionExpression& conversion) {
            if (allowPackedCast && resizesNamedValue(conversion))
                return;
            // A packed port pattern can promote a literal from bit to logic.
            // This does not change any of the adjacent signal lanes.
            if (conversion.isImplicit() && conversion.operand().kind == slang::ast::ExpressionKind::IntegerLiteral &&
                conversion.type->getBitWidth() == conversion.operand().type->getBitWidth() &&
                !conversion.operand().type->isFourState() && conversion.type->isFourState())
                return;
            if (!conversion.type || !conversion.operand().type ||
                conversion.type->getBitWidth() != conversion.operand().type->getBitWidth() ||
                conversion.type->isFourState() != conversion.operand().type->isFourState())
                changesRepresentation = true;
            self.visitDefault(conversion);
        },
        [](auto& self, const slang::ast::ElementSelectExpression& select) { select.value().visit(self); },
        [](auto& self, const slang::ast::RangeSelectExpression& select) { select.value().visit(self); });
    expr.visit(visitor);
    return changesRepresentation;
}

// A context-sized complement extends its operand before flipping it.
// A signedness function instead determines which extension follows it.
struct TransformedOperand {
    const slang::ast::Expression& signal;
    bool signExtend;
};

std::optional<TransformedOperand> transformedOperand(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    if (!expr.type->isIntegral())
        return std::nullopt;
    const auto width = expr.type->getBitWidth();
    const auto& actual = expr.unwrapImplicitConversions();
    const Expression* signal;
    bool signExtend;
    if (const auto* op = actual.as_if<UnaryExpression>()) {
        if (op->op != UnaryOperator::BitwiseNot || actual.type->getBitWidth() != width)
            return std::nullopt;
        signal = &op->operand().unwrapImplicitConversions();
        signExtend = signal->type->isSigned();
    } else if (const auto* call = actual.as_if<CallExpression>()) {
        if (!call->isSystemCall() || call->arguments().size() != 1 ||
            (call->getSubroutineName() != "$signed" && call->getSubroutineName() != "$unsigned"))
            return std::nullopt;
        signal = call->arguments().front();
        if (signal->type->getBitWidth() != actual.type->getBitWidth())
            return std::nullopt;
        signExtend = actual.type->isSigned();
    } else {
        return std::nullopt;
    }
    if (!signal->type->isIntegral() || !signal->type->getBitWidth() || signal->type->getBitWidth() > width ||
        expr.type->isFourState() != signal->type->isFourState() || hasNonIdentityConversion(*signal))
        return std::nullopt;
    return TransformedOperand{*signal, signExtend};
}

const slang::ast::AssignmentExpression* singleAssignment(const slang::ast::Statement& stmt, bool nonblocking = false) {
    using SK = slang::ast::StatementKind;
    switch (stmt.kind) {
    case SK::ExpressionStatement: {
        const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
        if (expr.kind != slang::ast::ExpressionKind::Assignment)
            return nullptr;
        const auto& assignment = expr.as<slang::ast::AssignmentExpression>();
        return assignment.isNonBlocking() == nonblocking && !assignment.isCompound() && !assignment.isLValueArg() &&
                       !assignment.timingControl
                   ? &assignment
                   : nullptr;
    }
    case SK::Block:
        return singleAssignment(stmt.as<slang::ast::BlockStatement>().body, nonblocking);
    case SK::List: {
        const slang::ast::Statement* only = nullptr;
        for (const auto* child : stmt.as<slang::ast::StatementList>().list) {
            if (!child)
                continue;
            if (only)
                return nullptr;
            only = child;
        }
        return only ? singleAssignment(*only, nonblocking) : nullptr;
    }
    default:
        return nullptr;
    }
}

std::optional<bool> knownIfBranch(const slang::ast::ConditionalStatement& statement) {
    if (statement.conditions.size() != 1 || statement.conditions.front().pattern)
        return std::nullopt;
    const auto* value = statement.conditions.front().expr->getConstant();
    if (!value || !*value)
        return std::nullopt;
    return value->isTrue();
}

std::optional<const slang::ast::Statement*> knownCaseBranch(const slang::ast::CaseStatement& statement,
                                                            const slang::ast::Symbol& owner) {
    if (statement.condition == slang::ast::CaseStatementCondition::Inside)
        return std::nullopt;
    if (const auto* selector = statement.expr.getConstant(); selector && !*selector)
        return std::nullopt;
    slang::ast::EvalContext context(owner);
    const auto [branch, known] = statement.getKnownBranch(context);
    if (!known)
        return std::nullopt;
    return branch;
}

const auto visitActiveIf = [](auto& self, const slang::ast::ConditionalStatement& statement) {
    if (const auto known = knownIfBranch(statement)) {
        if (*known)
            statement.ifTrue.visit(self);
        else if (statement.ifFalse)
            statement.ifFalse->visit(self);
    } else {
        self.visitDefault(statement);
    }
};

auto visitActiveCase(const slang::ast::Symbol& block) {
    return [&block](auto& self, const slang::ast::CaseStatement& statement) {
        if (const auto known = knownCaseBranch(statement, block)) {
            if (*known)
                (*known)->visit(self);
        } else {
            self.visitDefault(statement);
        }
    };
}

// Peel a (possibly multi-dimensional) ElementSelect chain down to its
// root NamedValue symbol. Reports the root array leaf name, whether ANY
// selector along the chain is a non-constant (variable) index, and
// whether the root symbol is an unpacked array (the storage shape DC
// turns into a memory/latch). Returns false when the expression is not
// rooted at a simple named unpacked-array element select.
bool resolveArrayElementSelect(const slang::ast::Expression* expr, std::string& rootName, bool& hasNonConstIndex,
                               std::vector<const slang::ast::Expression*>* nonConstSelectors = nullptr) {
    using slang::ast::ExpressionKind;
    hasNonConstIndex = false;
    const slang::ast::Expression* cur = expr;
    bool sawSelect = false;
    // Unwrap conversions and walk down through nested element selects.
    while (cur) {
        if (cur->kind == ExpressionKind::Conversion) {
            cur = &cur->as<slang::ast::ConversionExpression>().operand();
            continue;
        }
        if (cur->kind == ExpressionKind::ElementSelect) {
            auto& sel = cur->as<slang::ast::ElementSelectExpression>();
            auto* constant = sel.selector().getConstant();
            if (!(constant && *constant)) {
                hasNonConstIndex = true;
                if (nonConstSelectors)
                    nonConstSelectors->push_back(&sel.selector());
            }
            sawSelect = true;
            cur = &sel.value();
            continue;
        }
        break;
    }
    if (!sawSelect || !cur || cur->kind != ExpressionKind::NamedValue)
        return false;
    auto& named = cur->as<slang::ast::NamedValueExpression>();
    // Only unpacked arrays (register-file / memory storage) are at risk;
    // a packed-vector bit/part select is ordinary combinational fanout.
    if (!named.symbol.getType().isUnpackedArray())
        return false;
    rootName = std::string(named.symbol.name);
    return true;
}

// True when every value reference inside the selector expression resolves
// to one of the in-scope for-loop induction variables (so a sweep over
// these indices touches every array element). A selector that references
// any other signal (a register/port like `diag` / `i_waddr`) is a
// data-dependent partial address -> not loop-var-only.
bool selectorUsesOnlyLoopVars(const slang::ast::Expression& sel,
                              const std::unordered_set<const slang::ast::Symbol*>& loopVars) {
    bool onlyLoopVars = true;
    auto visitor = slang::ast::makeVisitor([&](auto& self, const slang::ast::NamedValueExpression& nv) {
        if (loopVars.find(&nv.symbol) == loopVars.end())
            onlyLoopVars = false;
        self.visitDefault(nv);
    });
    sel.visit(visitor);
    return onlyLoopVars;
}

// True when a conditional's controlling expression references a
// reset-named signal (rst / rst_n / *_rst* / reset variants). Used to
// skip the async-reset clear branch of a clocked block: writes there are
// the reset preset, not the functional next-state, so they neither
// establish nor clear the latch-inference verdict.
bool conditionReferencesReset(std::span<const slang::ast::ConditionalStatement::Condition> conds) {
    auto looksLikeReset = [](const std::string& s) {
        return s == "rst" || s.starts_with("rst_") || s.ends_with("_rst") || s.find("_rst_") != std::string::npos ||
               s == "reset" || s.starts_with("reset_") || s.ends_with("_reset") ||
               s.find("_reset_") != std::string::npos;
    };
    bool found = false;
    auto visitor = slang::ast::makeVisitor([&](auto& self, const slang::ast::NamedValueExpression& nv) {
        if (looksLikeReset(std::string(nv.symbol.name)))
            found = true;
        self.visitDefault(nv);
    });
    for (const auto& c : conds)
        c.expr->visit(visitor);
    return found;
}

// Elaboration loses the difference between .name(), an empty positional
// argument and an omitted pin. Index the syntax only for instances with opens.
struct OpenPortSyntax {
    const slang::syntax::HierarchicalInstanceSyntax* instance = nullptr;
    std::unordered_map<std::string_view, const slang::syntax::NamedPortConnectionSyntax*> named;
    bool wildcard = false;

    explicit OpenPortSyntax(const slang::ast::InstanceSymbol& child) {
        using namespace slang::syntax;
        const auto* syntax = child.getSyntax();
        if (!syntax || syntax->kind != SyntaxKind::HierarchicalInstance)
            return;
        instance = &syntax->as<HierarchicalInstanceSyntax>();
        for (const auto* connection : instance->connections) {
            if (connection->kind == SyntaxKind::NamedPortConnection) {
                const auto& pin = connection->as<NamedPortConnectionSyntax>();
                named.emplace(pin.name.valueText(), &pin);
            } else if (connection->kind == SyntaxKind::WildcardPortConnection) {
                wildcard = true;
            }
        }
    }

    std::optional<ConnectionGraph::OpenPort> site(std::string_view name, size_t index,
                                                  const slang::SourceManager* sources) const {
        using namespace slang::syntax;
        using OpenPort = ConnectionGraph::OpenPort;
        if (!instance)
            return std::nullopt;
        auto spelled = [&](OpenPort::Kind kind, slang::parsing::Token token) -> std::optional<OpenPort> {
            auto location = token.location();
            if (token.isMissing() || !location.valid() || location == slang::SourceLocation::NoLocation)
                return std::nullopt;
            if (sources && sources->isMacroLoc(location)) {
                // A pasted identifier can span several tokens. Only publish
                // a macro site when the complete spelling exists there.
                location = sources->getFullyOriginalLoc(location);
                if (!location.valid() || !sources->isFileLoc(location))
                    return std::nullopt;
                const auto text = sources->getSourceText(location.buffer());
                const auto raw = token.rawText();
                if (raw.empty() || location.offset() >= text.size() || !text.substr(location.offset()).starts_with(raw))
                    return std::nullopt;
            }
            return OpenPort{kind, location};
        };
        if (auto it = named.find(name); it != named.end()) {
            const auto& pin = *it->second;
            if (!pin.openParen || !pin.closeParen || pin.expr)
                return std::nullopt;
            return spelled(OpenPort::Kind::ExplicitOpen, pin.name);
        }
        if (wildcard)
            return std::nullopt;
        const auto& slots = instance->connections;
        if (named.empty() && index < slots.size()) {
            if (slots[index]->kind != SyntaxKind::EmptyPortConnection)
                return std::nullopt;
            if (slots.size() > 1) {
                // Point at the delimiter ending the slot, even if it contains a comment.
                auto end = index + 1 == slots.size() ? instance->closeParen : slots.elems()[2 * index + 1].token();
                return spelled(OpenPort::Kind::EmptyPositional, end);
            }
        }
        if (!instance->decl)
            return std::nullopt;
        return spelled(OpenPort::Kind::Omitted, instance->decl->name);
    }
};

slang::ast::ArgumentDirection inferInterfaceDirection(const slang::ast::PortConnection& conn) {
    const auto [_, modport] = conn.getIfaceConn();
    if (!modport)
        return slang::ast::ArgumentDirection::InOut;

    bool hasInput = false;
    bool hasOutput = false;
    for (const auto& member : modport->members()) {
        if (member.kind != slang::ast::SymbolKind::ModportPort)
            continue;

        const auto direction = member.as<slang::ast::ModportPortSymbol>().direction;
        if (direction == slang::ast::ArgumentDirection::In)
            hasInput = true;
        else if (direction == slang::ast::ArgumentDirection::Out)
            hasOutput = true;
        else if (direction == slang::ast::ArgumentDirection::InOut)
            return slang::ast::ArgumentDirection::InOut;
    }

    if (hasOutput && !hasInput)
        return slang::ast::ArgumentDirection::Out;
    if (hasInput && !hasOutput)
        return slang::ast::ArgumentDirection::In;
    return slang::ast::ArgumentDirection::InOut;
}

struct InterfaceUsage {
    bool read = false;
    bool written = false;
    bool unknownRead = false;
    bool unknownWrite = false;
    std::vector<std::pair<int64_t, int64_t>> readRanges;
    std::vector<std::pair<int64_t, int64_t>> writeRanges;
    std::vector<std::pair<int64_t, int64_t>> approximateReadRanges;
    std::vector<std::pair<int64_t, int64_t>> approximateWriteRanges;
};

struct SelectedRange {
    const slang::ast::Symbol* member = nullptr;
    int64_t left = 0;
    int64_t right = 0;
};

// One packed vector keeps its declared indices. Additional dimensions use
// offsets from the least significant bit of the entire object.
bool flatPackedArray(const slang::ast::Type& type) {
    return type.isPackedArray() && !type.isSimpleBitVector();
}

bool packedRecord(const slang::ast::Type& type) {
    const auto& record = type.getCanonicalType();
    return record.kind == slang::ast::SymbolKind::PackedStructType ||
           (record.isPackedUnion() && !record.isTaggedUnion());
}

int64_t wireRight(const slang::ast::Type& type) {
    return flatPackedArray(type) ? 0 : type.getFixedRange().right;
}

const slang::ast::Type& storageElement(const slang::ast::Type& type) {
    auto* element = &type;
    while (element->isUnpackedArray() && element->hasFixedRange())
        element = element->getArrayElementType();
    return *element;
}

uint32_t portWidth(const slang::ast::Type& type) {
    if (!type.isUnpackedArray() || !type.isFixedSize() || !storageElement(type).isIntegral())
        return type.getBitWidth();
    const auto width = type.getBitstreamWidth();
    return width <= UINT32_MAX ? uint32_t(width) : 0;
}

// Slang keeps indexed part-select operands as (base, width), not (left, right).
// Resolve their actual bounds only when both operands are elaboration-time
// constants and the entire interval lies within the selected packed range.
std::optional<std::pair<int64_t, int64_t>> constantRangeSelectBounds(const slang::ast::RangeSelectExpression& select,
                                                                     bool allowArray = false) {
    if (!select.type || !select.value().type || !select.value().type->hasFixedRange() ||
        (!select.value().type->isIntegral() && !(allowArray && select.value().type->isUnpackedArray())))
        return std::nullopt;
    const auto* first = select.left().getConstant();
    const auto* second = select.right().getConstant();
    if (!first || !second || !*first || !*second || !first->isInteger() || !second->isInteger())
        return std::nullopt;
    const auto firstValue = first->integer().as<int64_t>();
    const auto secondValue = second->integer().as<int64_t>();
    if (!firstValue || !secondValue)
        return std::nullopt;

    const auto declared = select.value().type->getFixedRange();
    // Part-select widths count elements of the selected dimension.
    const uint64_t stride = portWidth(*select.value().type) / declared.fullWidth();
    const auto width = portWidth(*select.type);
    if (!stride || !width || width % stride)
        return std::nullopt;
    const auto count = width / stride;
    int64_t left = *firstValue;
    int64_t right = *secondValue;
    if (select.getSelectionKind() != slang::ast::RangeSelectionKind::Simple) {
        if (right <= 0 || static_cast<uint64_t>(right) != count || left < declared.lower() || left > declared.upper())
            return std::nullopt;
        const int64_t span = right - 1;
        int64_t low = left;
        int64_t high = left;
        if (select.getSelectionKind() == slang::ast::RangeSelectionKind::IndexedUp) {
            if (span > static_cast<int64_t>(declared.upper()) - left)
                return std::nullopt;
            high += span;
        } else {
            if (span > left - static_cast<int64_t>(declared.lower()))
                return std::nullopt;
            low -= span;
        }
        left = declared.left >= declared.right ? high : low;
        right = declared.left >= declared.right ? low : high;
    }
    if (std::min(left, right) < declared.lower() || std::max(left, right) > declared.upper() ||
        static_cast<uint64_t>(std::max(left, right) - std::min(left, right)) + 1 != count)
        return std::nullopt;
    return std::pair{left, right};
}

// Only a direct constant bit/part select of one integral signal
// proves which lanes were accessed. Complex expressions stay whole-member
// may-flow; their subexpressions cannot be treated as positional wiring.
std::optional<SelectedRange> directSelectedRange(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    const slang::ast::Expression* current = &expr;
    while (current->kind == EK::Conversion)
        current = &current->as<slang::ast::ConversionExpression>().operand();

    const slang::ast::Expression* value = nullptr;
    int64_t left = 0;
    int64_t right = 0;
    if (current->kind == EK::RangeSelect) {
        const auto& select = current->as<slang::ast::RangeSelectExpression>();
        const auto bounds = constantRangeSelectBounds(select);
        if (!bounds)
            return std::nullopt;
        std::tie(left, right) = *bounds;
        value = &select.value();
    } else if (current->kind == EK::ElementSelect) {
        const auto& select = current->as<slang::ast::ElementSelectExpression>();
        const auto* index = select.selector().getConstant();
        if (!index || !*index || !index->isInteger())
            return std::nullopt;
        const auto indexValue = index->integer().as<int64_t>();
        if (!indexValue)
            return std::nullopt;
        left = right = *indexValue;
        value = &select.value();
    } else {
        return std::nullopt;
    }

    while (value->kind == EK::Conversion)
        value = &value->as<slang::ast::ConversionExpression>().operand();
    const slang::ast::Symbol* member = nullptr;
    if (value->kind == EK::MemberAccess)
        member = &value->as<slang::ast::MemberAccessExpression>().member;
    else if (value->kind == EK::NamedValue)
        member = &value->as<slang::ast::NamedValueExpression>().symbol;
    else if (value->kind == EK::HierarchicalValue)
        member = &value->as<slang::ast::HierarchicalValueExpression>().symbol;
    if (!member || (member->kind != slang::ast::SymbolKind::Net && member->kind != slang::ast::SymbolKind::Variable))
        return std::nullopt;
    const auto& type = member->as<slang::ast::ValueSymbol>().getType();
    if (!type.isIntegral() || !type.hasFixedRange() || type.getFixedRange().fullWidth() != type.getBitWidth())
        return std::nullopt;
    const auto declared = type.getFixedRange();
    if (std::min(left, right) < declared.lower() || std::max(left, right) > declared.upper())
        return std::nullopt;
    return SelectedRange{member, left, right};
}

// A single unconditional blocking assignment can resize a wire just
// like a continuous assignment. Leave compound expressions conservative.
// recordBitFlow validates each conversion and resolves the actual lanes.
bool simplePackedCopy(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    auto named = [](const Expression& part) {
        const auto& raw = part.unwrapImplicitConversions();
        const auto* cast = raw.as_if<ConversionExpression>();
        const auto& data = cast ? cast->operand() : raw;
        return data.kind == ExpressionKind::NamedValue || data.kind == ExpressionKind::HierarchicalValue;
    };
    if (expr.kind == ExpressionKind::Conversion)
        return named(expr);
    const auto* concat = expr.as_if<ConcatenationExpression>();
    return concat && std::ranges::all_of(concat->operands(), [&](const Expression* part) {
               return named(*part) || directSelectedRange(*part) || isConstantOnly(part) ||
                      part->kind == ExpressionKind::IntegerLiteral;
           });
}

// The spelling of a complete packed range must not bypass a driver check.
const slang::ast::Symbol* wholeSignal(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    if (const auto* named = expr.as_if<NamedValueExpression>())
        return &named->symbol;
    const auto* part = expr.as_if<RangeSelectExpression>();
    if (!part || part->value().kind != ExpressionKind::NamedValue)
        return nullptr;
    const auto selected = directSelectedRange(expr);
    if (!selected)
        return nullptr;
    const auto declared = part->value().type->getFixedRange();
    return selected->left == declared.left && selected->right == declared.right ? selected->member : nullptr;
}

// Only remove the unknown-call barrier when the complete body reads
// exactly the two input formals, without implicit state or side effects.
bool scalarBinaryFunction(const slang::ast::CallExpression& call) {
    using namespace slang::ast;
    if (call.isSystemCall() || call.arguments().size() != 2 || !call.type->isScalar() || call.thisClass())
        return false;
    const auto* fn = std::get<0>(call.subroutine);
    if (!fn || fn->defaultLifetime != VariableLifetime::Automatic || fn->getArguments().size() != 2)
        return false;
    const auto args = fn->getArguments();
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i]->direction != ArgumentDirection::In || !args[i]->getType().isScalar() || !call.arguments()[i] ||
            !call.arguments()[i]->type->isScalar())
            return false;
    }
    const auto* ret = fn->getBody().as_if<ReturnStatement>();
    const auto* op = ret && ret->expr ? ret->expr->as_if<BinaryExpression>() : nullptr;
    if (!op || (op->op != BinaryOperator::BinaryXor && op->op != BinaryOperator::BinaryXnor &&
                op->op != BinaryOperator::BinaryAnd && op->op != BinaryOperator::BinaryOr))
        return false;
    const auto* a = op->left().as_if<NamedValueExpression>();
    const auto* b = op->right().as_if<NamedValueExpression>();
    return a && b &&
           ((&a->symbol == args[0] && &b->symbol == args[1]) || (&b->symbol == args[0] && &a->symbol == args[1]));
}

// Raw operands in elaborator order. Indexed vectors need inDeclarationOrder.
std::span<const slang::ast::Expression* const> positionalParts(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    switch (expr.kind) {
    case ExpressionKind::Concatenation:
        return expr.as<ConcatenationExpression>().operands();
    case ExpressionKind::SimpleAssignmentPattern:
        return expr.as<SimpleAssignmentPatternExpression>().elements();
    case ExpressionKind::StructuredAssignmentPattern:
        return expr.as<StructuredAssignmentPatternExpression>().elements();
    case ExpressionKind::ReplicatedAssignmentPattern:
        return expr.as<ReplicatedAssignmentPatternExpression>().elements();
    default:
        return {};
    }
}

std::span<const slang::ast::Expression* const> packedParts(const slang::ast::Expression& expr) {
    if (!expr.type->isIntegral() || expr.kind == slang::ast::ExpressionKind::ReplicatedAssignmentPattern)
        return {};
    return positionalParts(expr);
}

// Keep only explicit literal lanes. Missing bindings, unknowns and
// conversions that resize the value are not evidence of a tie.
void literalBits(const slang::ast::Expression& expr, std::span<int8_t> bits) {
    using namespace slang::ast;
    const auto& value = expr.unwrapImplicitConversions();
    if (bits.empty() || value.type->getBitWidth() != bits.size())
        return;
    if (const auto* literal = value.as_if<IntegerLiteral>()) {
        const auto& n = literal->getValue();
        if (n.getBitWidth() == bits.size() && !n.hasUnknown())
            for (size_t i = 0; i < bits.size(); ++i)
                bits[i] = bool(n[int32_t(i)]);
    } else if (const auto* repeat = value.as_if<ReplicationExpression>()) {
        const auto width = repeat->concat().type->getBitWidth();
        if (width && bits.size() % width == 0)
            for (size_t i = 0; i < bits.size(); i += width)
                literalBits(repeat->concat(), bits.subspan(i, width));
    } else if (const auto parts = packedParts(value); !parts.empty()) {
        for (const auto* part : std::views::reverse(svlens::inDeclarationOrder(value, parts))) {
            const auto width = part->type->getBitWidth();
            if (width > bits.size())
                return;
            literalBits(*part, bits.first(width));
            bits = bits.subspan(width);
        }
    }
}

// Constant operands have no wire binding. Only a known lane can show
// that a gap elsewhere in a width-preserving input is partial.
bool hasKnownPadding(const slang::ast::Expression& value) {
    using namespace slang::ast;
    if (!value.type->getBitWidth())
        return false;
    if (value.kind == ExpressionKind::IntegerLiteral)
        return !value.as<IntegerLiteral>().getValue().hasUnknown();
    if (const auto* literal = value.as_if<UnbasedUnsizedIntegerLiteral>())
        return !literal->getValue().hasUnknown();
    if (const auto* ref = value.as_if<NamedValueExpression>(); ref && ref->symbol.kind == SymbolKind::Parameter) {
        const auto& constant = ref->symbol.as<ParameterSymbol>().getValue();
        return constant.isInteger() && !constant.integer().hasUnknown();
    }
    if (const auto* repeat = value.as_if<ReplicationExpression>())
        return hasKnownPadding(repeat->concat());
    if (const auto* cast = value.as_if<ConversionExpression>(); cast && resizesNamedValue(*cast))
        return !cast->type->isSigned() && cast->type->getBitWidth() > cast->operand().type->getBitWidth();
    if (const auto* constant = value.getConstant(); constant && constant->isInteger())
        return !constant->integer().hasUnknown();
    return std::ranges::any_of(packedParts(value), [](const auto* part) { return hasKnownPadding(*part); });
}

// Whole-interface ports have no declared modport direction. Infer a member's
// local use from the child's elaborated assignments and control expressions.
// Unused members are omitted, avoiding fabricated links across the bundle.
std::unordered_map<const slang::ast::Symbol*, InterfaceUsage>
scanInterfaceUsage(const slang::ast::InstanceSymbol& child, const slang::ast::InstanceSymbol& iface) {
    std::unordered_map<const slang::ast::Symbol*, InterfaceUsage> usage;
    for (const auto& member : iface.body.members()) {
        if (member.kind == slang::ast::SymbolKind::Net || member.kind == slang::ast::SymbolKind::Variable)
            usage.emplace(&member, InterfaceUsage{});
    }

    auto mark = [&](const slang::ast::Symbol& symbol, bool write,
                    std::optional<std::pair<int64_t, int64_t>> range = std::nullopt, bool approximate = false) {
        if (auto it = usage.find(&symbol); it != usage.end()) {
            if (write) {
                it->second.written = true;
                if (range) {
                    if (approximate)
                        it->second.approximateWriteRanges.push_back(*range);
                    else
                        it->second.writeRanges.push_back(*range);
                } else {
                    it->second.unknownWrite = true;
                }
            } else {
                it->second.read = true;
                if (range) {
                    if (approximate)
                        it->second.approximateReadRanges.push_back(*range);
                    else
                        it->second.readRanges.push_back(*range);
                } else {
                    it->second.unknownRead = true;
                }
            }
        }
    };
    auto markSelected = [&](const slang::ast::Expression& selected, bool write) {
        if (const auto range = directSelectedRange(selected); range && usage.contains(range->member)) {
            mark(*range->member, write, std::pair{range->left, range->right}, true);
            return true;
        }
        return false;
    };
    auto visitRefs = [&](const slang::ast::Expression& expr, bool write) {
        auto refs = slang::ast::makeVisitor(
            [&](auto&, const slang::ast::NamedValueExpression& ref) { mark(ref.symbol, write); },
            [&](auto&, const slang::ast::HierarchicalValueExpression& ref) { mark(ref.symbol, write); },
            [&](auto&, const slang::ast::ArbitrarySymbolExpression& ref) { mark(*ref.symbol, write); },
            [&](auto& self, const slang::ast::ConditionalExpression& ref) {
                if (const auto* known = ref.knownSide())
                    known->visit(self);
                else
                    self.visitDefault(ref);
            },
            [&](auto& self, const slang::ast::RangeSelectExpression& ref) {
                if (!markSelected(ref, write))
                    self.visitDefault(ref);
            },
            [&](auto& self, const slang::ast::ElementSelectExpression& ref) {
                if (!markSelected(ref, write))
                    self.visitDefault(ref);
            },
            [&](auto& self, const slang::ast::MemberAccessExpression& ref) {
                mark(ref.member, write);
                self.visitDefault(ref);
            });
        expr.visit(refs);
    };
    auto scanSide = [&](const slang::ast::Expression& expr, bool write) {
        if (const auto selected = directSelectedRange(expr); selected && usage.contains(selected->member)) {
            mark(*selected->member, write, std::pair{selected->left, selected->right});
            return;
        }
        visitRefs(expr, write);
    };
    auto scanAssignment = [&](const slang::ast::AssignmentExpression& assignment) {
        scanSide(assignment.left(), true);
        scanSide(assignment.right(), false);
    };

    auto scanScope = [&](auto&& self, const slang::ast::Scope& scope) -> void {
        for (const auto& member : scope.members()) {
            if (member.kind == slang::ast::SymbolKind::ContinuousAssign) {
                const auto& expr = member.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
                if (expr.kind == slang::ast::ExpressionKind::Assignment)
                    scanAssignment(expr.as<slang::ast::AssignmentExpression>());
            } else if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
                const auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
                auto visitor = slang::ast::makeVisitor(
                    [&](auto&, const slang::ast::AssignmentExpression& assignment) { scanAssignment(assignment); },
                    visitActiveIf, visitActiveCase(block),
                    [&](auto& self, const slang::ast::ConditionalExpression& ref) {
                        if (const auto* known = ref.knownSide())
                            known->visit(self);
                        else
                            self.visitDefault(ref);
                    },
                    [&](auto& self, const slang::ast::RangeSelectExpression& ref) {
                        if (!markSelected(ref, false))
                            self.visitDefault(ref);
                    },
                    [&](auto& self, const slang::ast::ElementSelectExpression& ref) {
                        if (!markSelected(ref, false))
                            self.visitDefault(ref);
                    },
                    [&](auto&, const slang::ast::HierarchicalValueExpression& ref) { mark(ref.symbol, false); },
                    [&](auto&, const slang::ast::NamedValueExpression& ref) { mark(ref.symbol, false); },
                    [&](auto& self, const slang::ast::MemberAccessExpression& ref) {
                        mark(ref.member, false);
                        self.visitDefault(ref);
                    });
                block.getBody().visit(visitor);
            } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
                const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
                if (!block.isUninstantiated)
                    self(self, block);
            } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
                const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
                for (const auto* entry : array.entries) {
                    if (entry && !entry->isUninstantiated)
                        self(self, *entry);
                }
            }
        }
    };
    scanScope(scanScope, child.body);
    return usage;
}

const slang::ast::Symbol* namedBaseSymbol(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
        return &expr.as<slang::ast::NamedValueExpression>().symbol;
    case EK::MemberAccess:
        return namedBaseSymbol(expr.as<slang::ast::MemberAccessExpression>().value());
    case EK::ElementSelect:
        return namedBaseSymbol(expr.as<slang::ast::ElementSelectExpression>().value());
    case EK::RangeSelect:
        return namedBaseSymbol(expr.as<slang::ast::RangeSelectExpression>().value());
    case EK::Conversion:
        return namedBaseSymbol(expr.as<slang::ast::ConversionExpression>().operand());
    case EK::Assignment:
        return namedBaseSymbol(expr.as<slang::ast::AssignmentExpression>().left());
    default:
        return nullptr;
    }
}

bool isReduction(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    const auto* op = expr.as_if<UnaryExpression>();
    return op && (op->op == UnaryOperator::BitwiseXor || op->op == UnaryOperator::BitwiseXnor ||
                  op->op == UnaryOperator::BitwiseAnd || op->op == UnaryOperator::BitwiseNand ||
                  op->op == UnaryOperator::BitwiseOr || op->op == UnaryOperator::BitwiseNor);
}

bool reductionInput(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    if (expr.kind != ExpressionKind::BinaryOp || expr.type->getBitWidth() != 1)
        return isReduction(expr);
    // An outer XOR with a parity mode bit still consumes the byte.
    bool found = false;
    auto visitor = makeVisitor([&](auto& self, const UnaryExpression& op) {
        found |= isReduction(op);
        if (!found)
            self.visitDefault(op);
    });
    expr.visit(visitor);
    return found;
}

std::vector<const slang::ast::Expression*> runtimeSelectors(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    std::vector<const Expression*> selectors;
    auto visitor = makeVisitor(
        [&](auto& self, const ElementSelectExpression& select) {
            if (!isConstantOnly(&select.selector()))
                selectors.push_back(&select.selector());
            select.value().visit(self);
        },
        [&](auto& self, const RangeSelectExpression& select) {
            if (!isConstantOnly(&select.left()))
                selectors.push_back(&select.left());
            select.value().visit(self);
        });
    expr.visit(visitor);
    return selectors;
}

std::string netKeyForExpression(const slang::ast::Expression& expr, const std::string& name, bool absolute,
                                const std::string& scopePath) {
    if (absolute)
        return name;
    if (const auto* symbol = namedBaseSymbol(expr)) {
        const auto declaredPath = symbol->getHierarchicalPath();
        if (const auto dot = declaredPath.rfind('.'); dot != std::string::npos)
            return declaredPath.substr(0, dot) + "::" + name;
    }
    return scopePath + "::" + name;
}

// A netMap_ key ("scope::name") as a hierarchical name ("scope.name").
std::string hierarchicalNetName(const std::string& key) {
    const auto separator = key.find("::");
    if (separator == std::string::npos)
        return key;
    return key.substr(0, separator) + "." + key.substr(separator + 2);
}

// Widths on the net side of a module-port connection. slang wraps an input's
// expression in conversions toward the port type, and an output's in an
// implied assignment whose target is the net. `net` is the net expression's
// own width; `narrowest` also counts the port and every conversion between
// them, since an explicit size cast can be narrower than both. A nonintegral
// step gives nullopt.
struct ConnectionWidths {
    uint32_t net = 0;
    uint32_t narrowest = 0;
    // The net's hierarchical path when it is a named or hierarchical
    // reference. A hierarchical reference (`u_if.d`) keeps a scope-relative
    // netMap_ key whose name is already a full path.
    std::string name;
    bool positional = true;
    bool signExtend = false;
};

std::optional<ConnectionWidths> connectionWidths(const slang::ast::Expression& expr, uint32_t portWidth) {
    using EK = slang::ast::ExpressionKind;
    const slang::ast::Expression* current = &expr;
    if (current->kind == EK::Assignment)
        current = &current->as<slang::ast::AssignmentExpression>().left();
    uint32_t narrowest = portWidth;
    bool positional = true;
    bool signExtend = false;
    while (true) {
        if (!current->type || !current->type->isIntegral() || current->type->getBitWidth() == 0)
            return std::nullopt;
        narrowest = std::min(narrowest, static_cast<uint32_t>(current->type->getBitWidth()));
        if (current->kind != EK::Conversion) {
            std::string name;
            if (current->kind == EK::NamedValue || current->kind == EK::HierarchicalValue)
                name = current->as<slang::ast::ValueExpressionBase>().symbol.getHierarchicalPath();
            return ConnectionWidths{static_cast<uint32_t>(current->type->getBitWidth()), narrowest, std::move(name),
                                    positional, signExtend};
        }
        const auto& conversion = current->as<slang::ast::ConversionExpression>();
        const auto& operand = conversion.operand();
        if (current->type->getBitWidth() > operand.type->getBitWidth())
            signExtend = operand.type->isSigned();
        if (current->type->isFourState() != operand.type->isFourState() ||
            (!conversion.isImplicit() && current->type->isSigned() != operand.type->isSigned()))
            positional = false;
        current = &operand;
    }
}

} // namespace

ConnectionExtractor::ConnectionExtractor(slang::ast::Compilation& compilation, const std::string& topModule,
                                         int maxDepth, bool captureDeclarations)
    : compilation_(compilation), topModule_(topModule), maxDepth_(maxDepth), captureDeclarations_(captureDeclarations) {
}

// Round 33 deslop: shared helper for the modport-rendezvous logic
// used by HierarchicalValue and ArbitrarySymbol cases. Returns the
// underlying signal's absolute hier path when `sym` is a ModportPort
// with a non-null internalSymbol; empty string otherwise. The empty
// return is the caller's signal to fall back to scope-relative
// keying without claiming is_absolute=true.
static std::string modportInternalAbsPath(const slang::ast::Symbol& sym) {
    if (sym.kind != slang::ast::SymbolKind::ModportPort)
        return {};
    auto& mpp = sym.as<slang::ast::ModportPortSymbol>();
    if (!mpp.internalSymbol)
        return {};
    return mpp.internalSymbol->getHierarchicalPath();
}

ConnectionExtractor::ResolvedExpr ConnectionExtractor::resolveExpr(
    const slang::ast::Expression* expr) {
    ResolvedExpr result;
    if (!expr)
        return result;

    switch (expr->kind) {
        case slang::ast::ExpressionKind::NamedValue: {
            auto& named = expr->as<slang::ast::NamedValueExpression>();
            if (named.symbol.kind == slang::ast::SymbolKind::EnumValue ||
                named.symbol.kind == slang::ast::SymbolKind::Parameter ||
                named.symbol.kind == slang::ast::SymbolKind::TypeParameter) {
                result.tieOff = true;
                return result;
            }
            result.netNames.push_back(std::string(named.symbol.name));
            return result;
        }
        case slang::ast::ExpressionKind::HierarchicalValue: {
            // Round 30 US-R05 / Round 32 WARN-1 / Round 33 deslop:
            // for ModportPort references, follow internalSymbol to the
            // underlying signal's hier path so the consumer-side key
            // rendezvous with the modport-expansion side
            // ("top.inst.data"). Otherwise the bare hier path goes
            // through the modport scope ("top.inst.slave.data") and
            // would silently fail to pair; fall back to
            // scope-relative keying without is_absolute=true.
            auto& hier = expr->as<slang::ast::HierarchicalValueExpression>();
            std::string hp = modportInternalAbsPath(hier.symbol);
            if (!hp.empty()) {
                result.netNames.push_back(std::move(hp));
                result.is_absolute = true;
            } else {
                auto fallback = hier.symbol.getHierarchicalPath();
                result.netNames.push_back(
                    fallback.empty() ? std::string(hier.symbol.name)
                                     : fallback);
            }
            return result;
        }
        case slang::ast::ExpressionKind::ArbitrarySymbol: {
            // Round 30 US-R05 / Round 33 INFO-2: same rendezvous logic
            // as HierarchicalValue. For non-ModportPort symbols,
            // promote to absolute path only when hp differs from the
            // leaf name (i.e. the symbol lives under an instance).
            auto& symbolExpr = expr->as<slang::ast::ArbitrarySymbolExpression>();
            std::string leaf{symbolExpr.symbol->name};
            std::string hp = modportInternalAbsPath(*symbolExpr.symbol);
            if (hp.empty()) {
                auto raw = symbolExpr.symbol->getHierarchicalPath();
                if (!raw.empty() && raw != leaf)
                    hp = std::move(raw);
            }
            if (!hp.empty()) {
                result.netNames.push_back(std::move(hp));
                result.is_absolute = true;
            } else {
                result.netNames.push_back(std::move(leaf));
            }
            return result;
        }
        case slang::ast::ExpressionKind::Conversion: {
            auto& conv = expr->as<slang::ast::ConversionExpression>();
            return resolveExpr(&conv.operand());
        }
        case slang::ast::ExpressionKind::Assignment: {
            auto& assign = expr->as<slang::ast::AssignmentExpression>();
            return resolveExpr(&assign.left());
        }
        case slang::ast::ExpressionKind::RangeSelect: {
            auto& sel = expr->as<slang::ast::RangeSelectExpression>();
            result = resolveExpr(&sel.value());

            std::string left = "?", right = "?";
            if (auto* constant = sel.left().getConstant(); constant && *constant)
                left = constant->toString();
            if (auto* constant = sel.right().getConstant(); constant && *constant)
                right = constant->toString();

            if (left == "?" || right == "?") {
                result.approximate = true;
                for (auto& name : result.netNames)
                    name += "[?]";
                return result;
            }

            for (auto& name : result.netNames)
                name += "[" + left + ":" + right + "]";
            return result;
        }
        case slang::ast::ExpressionKind::ElementSelect: {
            auto& sel = expr->as<slang::ast::ElementSelectExpression>();
            result = resolveExpr(&sel.value());

            std::string index = "?";
            if (auto* constant = sel.selector().getConstant(); constant && *constant)
                index = constant->toString();

            if (index == "?")
                result.approximate = true;

            for (auto& name : result.netNames)
                name += "[" + index + "]";
            return result;
        }
        case slang::ast::ExpressionKind::MemberAccess: {
            auto& access = expr->as<slang::ast::MemberAccessExpression>();
            // Round 30 US-R05: ModportPort access where internalSymbol
            // is known -- emit the underlying signal's absolute hier
            // path as the netName. The modport-expansion side emits a
            // matching abs-path entry into netMap_ so the connection
            // forms (same key on both sides). Keep approximate=false
            // so WidthChecker can compare widths.
            if (access.member.kind == slang::ast::SymbolKind::ModportPort) {
                auto& mpp = access.member.as<slang::ast::ModportPortSymbol>();
                if (mpp.internalSymbol) {
                    ResolvedExpr r;
                    r.netNames.push_back(mpp.internalSymbol->getHierarchicalPath());
                    r.is_absolute = true;
                    return r;
                }
            }
            result = resolveExpr(&access.value());
            if (access.member.kind == slang::ast::SymbolKind::Modport ||
                access.member.kind == slang::ast::SymbolKind::ModportPort) {
                result.approximate = true;
                return result;
            }

            for (auto& name : result.netNames)
                name += "." + std::string(access.member.name);
            return result;
        }
        case slang::ast::ExpressionKind::Concatenation: {
            auto& concat = expr->as<slang::ast::ConcatenationExpression>();
            bool allTieOff = true;

            for (auto* operand : concat.operands()) {
                auto child = resolveExpr(operand);
                appendUnique(result.netNames, child.netNames);
                result.approximate = result.approximate || child.approximate;
                allTieOff &= child.tieOff || (child.netNames.empty() && isConstantOnly(operand));
            }

            if (!result.netNames.empty())
                result.approximate = true;
            result.tieOff = result.netNames.empty() && allTieOff;
            return result;
        }
        case slang::ast::ExpressionKind::Replication: {
            auto& replication = expr->as<slang::ast::ReplicationExpression>();
            result = resolveExpr(&replication.concat());
            if (!result.netNames.empty())
                result.approximate = true;
            return result;
        }
        case slang::ast::ExpressionKind::Streaming: {
            auto& streaming = expr->as<slang::ast::StreamingConcatenationExpression>();
            bool allTieOff = true;

            for (const auto& stream : streaming.streams()) {
                auto child = resolveExpr(stream.operand.get());
                appendUnique(result.netNames, child.netNames);
                result.approximate = result.approximate || child.approximate;
                allTieOff &= child.tieOff || (child.netNames.empty() && isConstantOnly(stream.operand.get()));
            }

            if (!result.netNames.empty())
                result.approximate = true;
            result.tieOff = result.netNames.empty() && allTieOff;
            return result;
        }
        case slang::ast::ExpressionKind::EmptyArgument:
            return result;
        default:
            result.tieOff = isConstantOnly(expr);
            return result;
    }
}

// A member can be rooted in a constant unpacked-array element such as
// `bank[0].payload`. Its bracketed key names one storage object. A packed
// select or variable index in that path cannot be treated the same way.
static std::optional<uint64_t> unpackedOffset(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::NamedValue)
        return 0;
    if (expr.kind == EK::Conversion)
        return unpackedOffset(expr.as<slang::ast::ConversionExpression>().operand());
    if (expr.kind == EK::MemberAccess)
        return unpackedOffset(expr.as<slang::ast::MemberAccessExpression>().value());
    if (expr.kind != EK::ElementSelect)
        return std::nullopt;
    const auto& select = expr.as<slang::ast::ElementSelectExpression>();
    if (!select.value().type || !select.value().type->isUnpackedArray() || !select.value().type->hasFixedRange())
        return std::nullopt;
    const auto* constant = select.selector().getConstant();
    if (!constant || !*constant || !constant->isInteger())
        return std::nullopt;
    const auto index = constant->integer().as<int64_t>();
    if (!index)
        return std::nullopt;
    const auto range = select.value().type->getFixedRange();
    auto base = unpackedOffset(select.value());
    if (!base || *index < range.lower() || *index > range.upper())
        return std::nullopt;
    return *base + uint64_t(std::abs(*index - range.right)) * expr.type->getBitstreamWidth();
}

// A scaled base (i * Width +: Width) can select aligned lanes only.
// Evaluate small, single-variable expressions with SystemVerilog sizing.
// An empty set leaves the conservative type bounds in effect.
static std::set<int64_t> indexValues(const slang::ast::Expression& index) {
    using namespace slang::ast;
    if (index.kind != ExpressionKind::BinaryOp)
        return {};
    const ValueSymbol* input = nullptr;
    auto supported = [&](auto&& self, const Expression& expr) -> bool {
        if (isConstantOnly(&expr) || expr.kind == ExpressionKind::IntegerLiteral)
            return true;
        if (expr.kind == ExpressionKind::Conversion)
            return self(self, expr.as<ConversionExpression>().operand());
        if (expr.kind == ExpressionKind::BinaryOp) {
            const auto& op = expr.as<BinaryExpression>();
            return self(self, op.left()) && self(self, op.right());
        }
        if (expr.kind != ExpressionKind::NamedValue || !expr.type->isIntegral() || expr.type->getBitWidth() > 8)
            return false;
        const auto& symbol = expr.as<NamedValueExpression>().symbol;
        if (input && input != &symbol)
            return false;
        input = &symbol;
        return true;
    };
    if (!supported(supported, index) || !input)
        return {};
    const auto& type = input->getType();
    EvalContext context(*input);
    context.pushEmptyFrame();
    auto* local = context.createLocal(input);
    std::set<int64_t> values;
    for (uint32_t i = 0; i < (1u << type.getBitWidth()); ++i) {
        *local = slang::SVInt(type.getBitWidth(), i, type.isSigned());
        const auto result = index.eval(context);
        if (!result || !result.isInteger())
            return {};
        const auto value = result.integer().as<int64_t>();
        if (!value)
            return {};
        values.insert(*value);
    }
    return values;
}

// Project each legal selector value onto its declaration. A part select
// can extend past an end, so keep the offset of the first surviving bit.
std::vector<ConnectionExtractor::Candidate> ConnectionExtractor::runtimeRanges(const slang::ast::Expression& expr,
                                                                               const std::string& scopePath) {
    using namespace slang::ast;
    using EK = ExpressionKind;
    std::vector<const Expression*> path;
    const auto* base = &expr;
    bool dynamic = false;
    while (true) {
        path.push_back(base);
        const Expression* index = nullptr;
        if (base->kind == EK::MemberAccess) {
            const auto& field = base->as<MemberAccessExpression>();
            if (field.member.kind != SymbolKind::Field ||
                field.value().type->getCanonicalType().kind != SymbolKind::PackedStructType)
                return {};
            base = &field.value();
        } else if (base->kind == EK::ElementSelect) {
            const auto& part = base->as<ElementSelectExpression>();
            index = &part.selector();
            base = &part.value();
        } else if (base->kind == EK::RangeSelect) {
            const auto& part = base->as<RangeSelectExpression>();
            index = &part.left();
            base = &part.value();
        } else {
            path.pop_back();
            break;
        }
        if (index && !isConstantOnly(index))
            dynamic = true;
    }
    if (!dynamic || base->kind != EK::NamedValue || !base->type->isFixedSize() ||
        base->type->getBitstreamWidth() > 4096)
        return {};
    const auto& root = base->as<NamedValueExpression>().symbol;
    std::vector<Candidate> ranges{{{netKeyForExpression(*base, std::string(root.name), false, scopePath)}}};
    auto setBounds = [](WireRange& wire, const Type& type) {
        const auto declared = type.getFixedRange();
        const bool flat = declared.fullWidth() != type.getBitWidth();
        wire.left = flat ? int64_t(type.getBitWidth()) - 1 : declared.left;
        wire.right = flat ? 0 : declared.right;
    };
    if (base->type->isIntegral())
        setBounds(ranges.front().wire, *base->type);
    for (const auto* node : std::views::reverse(path)) {
        const auto& type = *base->type;
        base = node;
        if (!type.hasFixedRange())
            return {};
        const auto declared = type.getFixedRange();
        const auto width = node->type->getBitWidth();
        if (node->kind == EK::MemberAccess) {
            const auto field = node->as<MemberAccessExpression>().member.as<FieldSymbol>().bitOffset;
            for (auto& piece : ranges) {
                piece.wire.right += field;
                piece.wire.left = piece.wire.right + width - 1;
            }
            continue;
        }
        const auto* part = node->as_if<RangeSelectExpression>();
        const auto& index = part ? part->left() : node->as<ElementSelectExpression>().selector();
        const auto stride = type.isIntegral() ? type.getBitWidth() / declared.fullWidth() : 0;
        if (part && (!stride || width % stride))
            return {};
        const int64_t span = part ? width / stride - 1 : 0;
        const bool down =
            part && (part->getSelectionKind() == RangeSelectionKind::IndexedDown ||
                     (part->getSelectionKind() == RangeSelectionKind::Simple && declared.left >= declared.right));
        int64_t first = declared.lower() - (down ? 0 : span);
        int64_t last = declared.upper() + (down ? span : 0);
        if (isConstantOnly(&index)) {
            if (!index.getConstant()->isInteger())
                return {};
            const auto i = index.getConstant()->integer().as<int64_t>();
            if (!i || *i < first || *i > last)
                return {};
            first = last = *i;
        } else {
            if (!index.type->isIntegral() || (part && part->getSelectionKind() == RangeSelectionKind::Simple))
                return {};
            const auto bits = index.type->getBitWidth();
            if (bits && bits <= 33) {
                const auto limit = int64_t{1} << (bits - index.type->isSigned());
                first = std::max<int64_t>(first, index.type->isSigned() ? -limit : 0);
                last = std::min(last, limit - 1);
            }
        }
        const auto mask = part ? svlens::IndexMask{} : svlens::indexMask(index, declared);
        const auto values = indexValues(index);
        const auto count = values.empty() ? uint64_t(last - first + 1) : values.size();
        if (last < first || count * ranges.size() * std::max(1u, width) > 65536)
            return {};
        std::vector<Candidate> next;
        for (const auto& parent : ranges) {
            for (auto i = first; i <= last; ++i) {
                if (!mask.allows(i) || (!values.empty() && !values.contains(i)))
                    continue;
                auto piece = parent;
                auto& wire = piece.wire;
                if (type.isUnpackedArray()) {
                    wire.baseKey += fmt::format("[{}]", i);
                    wire.storageOffset += std::abs(i - declared.right) * node->type->getBitstreamWidth();
                    if (node->type->isIntegral())
                        setBounds(wire, *node->type);
                } else {
                    if (!stride || !width || !type.isIntegral())
                        return {};
                    const auto low = down ? i - span : i;
                    const auto high = low + span;
                    const auto ascending = declared.left < declared.right;
                    const auto start = ascending ? declared.right - high : low - declared.right;
                    const auto skip = std::max<int64_t>(0, -start);
                    const auto count = std::min<int64_t>(declared.fullWidth(), start + span + 1) - (start + skip);
                    if (count <= 0 || (count != span + 1 && node != &expr))
                        return {};
                    const int64_t step = wire.left >= wire.right ? 1 : -1;
                    wire.right += step * (start + skip) * int64_t(stride);
                    wire.left = wire.right + step * (count * int64_t(stride) - 1);
                    piece.offset = static_cast<uint32_t>(skip * stride);
                }
                next.push_back(std::move(piece));
            }
        }
        ranges = std::move(next);
    }
    return ranges;
}

// Enumerate fixed words in increasing storage order. The actual and
// formal use separate subscripts even when their directions differ.
std::vector<ConnectionExtractor::WireRange> ConnectionExtractor::arrayWords(const slang::ast::Expression& expr,
                                                                            const std::string& scopePath) {
    using namespace slang::ast;
    const auto width = portWidth(*expr.type);
    if (!width || !expr.type->isUnpackedArray())
        return {};
    const auto* base = &expr;
    uint64_t start = 0;
    if (const auto* slice = base->as_if<RangeSelectExpression>()) {
        const auto bounds = constantRangeSelectBounds(*slice, true);
        base = &slice->value();
        if (!bounds || !base->type->isUnpackedArray())
            return {};
        const auto range = base->type->getFixedRange();
        start = std::abs(bounds->second - range.right) * base->type->getArrayElementType()->getBitstreamWidth();
    }
    const auto offset = unpackedOffset(*base);
    if (!offset)
        return {};
    while (const auto* row = base->as_if<ElementSelectExpression>())
        base = &row->value();
    const auto* ref = base->as_if<NamedValueExpression>();
    if (!ref)
        return {};
    const auto key = netKeyForExpression(*ref, std::string(ref->symbol.name), false, scopePath);
    return arrayWords(*ref->type, key, start + *offset, width);
}

std::vector<ConnectionExtractor::WireRange>
ConnectionExtractor::arrayWords(const slang::ast::Type& type, const std::string& key, uint64_t start, uint32_t count) {
    std::vector<WireRange> words;
    const auto total = portWidth(type);
    const auto width = count ? count : total;
    const auto& word = storageElement(type);
    if (!type.isUnpackedArray() || !width || width > 4096 || start > total || width > total - start ||
        !word.isIntegral() || !word.hasFixedRange() || !word.getBitWidth() || width % word.getBitWidth())
        return words;
    const auto declared = word.getFixedRange();
    const int64_t left = flatPackedArray(word) ? int64_t(word.getBitWidth()) - 1 : declared.left;
    const int64_t right = wireRight(word);
    for (uint64_t offset = start; offset < start + width; offset += word.getBitWidth()) {
        auto name = key;
        auto ordinal = offset;
        for (auto* current = &type; current->isUnpackedArray();) {
            const auto bounds = current->getFixedRange();
            current = current->getArrayElementType();
            const auto stride = current->getBitstreamWidth();
            const auto index = bounds.right + (bounds.left < bounds.right ? -1 : 1) * int64_t(ordinal / stride);
            name += fmt::format("[{}]", index);
            ordinal %= stride;
        }
        words.push_back({std::move(name), left, right, offset});
    }
    return words;
}

std::optional<ConnectionExtractor::WireRange> ConnectionExtractor::resolveWireRange(const slang::ast::Expression& expr,
                                                                                    const std::string& scopePath,
                                                                                    uint32_t portWidth) {
    using EK = slang::ast::ExpressionKind;
    const slang::ast::Expression* current = &expr;
    while (current->kind == EK::Conversion || current->kind == EK::Assignment) {
        if (current->kind == EK::Conversion)
            current = &current->as<slang::ast::ConversionExpression>().operand();
        else
            current = &current->as<slang::ast::AssignmentExpression>().left();
    }
    if (portWidth == 0)
        return std::nullopt;

    // Packed elements and struct fields occupy ordinal slices of an
    // aggregate wire. Runtime selections are handled by runtimeRanges.
    if ((current->kind == EK::MemberAccess || current->kind == EK::ElementSelect) && current->type &&
        current->type->getBitWidth() == portWidth) {
        const slang::ast::Expression* node = current;
        uint64_t offset = 0;
        bool selectedPackedField = false;
        while (node->kind == EK::MemberAccess || node->kind == EK::ElementSelect) {
            if (node->kind == EK::MemberAccess) {
                const auto& member = node->as<slang::ast::MemberAccessExpression>();
                const auto& value = member.value();
                const auto fieldOffset = member.member.kind == slang::ast::SymbolKind::Field
                                             ? member.member.as<slang::ast::FieldSymbol>().bitOffset
                                             : 0;
                if (value.type && value.type->getCanonicalType().isTaggedUnion())
                    return std::nullopt;
                if (member.member.kind != slang::ast::SymbolKind::Field || !value.type || !node->type ||
                    !packedRecord(*value.type) || fieldOffset > value.type->getBitWidth() ||
                    node->type->getBitWidth() > value.type->getBitWidth() - fieldOffset)
                    break;
                offset += fieldOffset;
                selectedPackedField = true;
                node = &value;
            } else {
                const auto& select = node->as<slang::ast::ElementSelectExpression>();
                const auto& value = select.value();
                const auto* constant = select.selector().getConstant();
                if (!value.type || !value.type->isPackedArray() || !value.type->hasFixedRange() || !node->type)
                    break;
                const auto range = value.type->getFixedRange();
                const auto elementWidth = node->type->getBitWidth();
                if (elementWidth == 0 ||
                    static_cast<uint64_t>(range.fullWidth()) * elementWidth != value.type->getBitWidth())
                    break;
                if (constant && *constant && constant->isInteger()) {
                    const auto index = constant->integer().as<int64_t>();
                    if (!index || *index < range.lower() || *index > range.upper())
                        break;
                    offset += static_cast<uint64_t>(std::abs(*index - range.right)) * elementWidth;
                } else
                    break;
                node = &value;
            }
        }
        const auto storage = unpackedOffset(*node);
        // This is a single interval even on a wide record. Falling back to
        // field-local indices can make disjoint members appear to overlap.
        if (selectedPackedField && storage && (node->kind == EK::NamedValue || node->kind == EK::ElementSelect) &&
            node->type && node->type->isIntegral() && node->type->hasFixedRange()) {
            const auto resolved = resolveExpr(node);
            if (!resolved.approximate && !resolved.tieOff && resolved.netNames.size() == 1) {
                const auto rootWidth = node->type->getBitWidth();
                if (offset + portWidth <= rootWidth)
                    return WireRange{
                        netKeyForExpression(*node, resolved.netNames.front(), resolved.is_absolute, scopePath),
                        static_cast<int64_t>(offset + portWidth - 1), static_cast<int64_t>(offset), *storage};
            }
        }
    }

    const slang::ast::Expression* base = current;
    int64_t left = 0;
    int64_t right = 0;
    if (current->kind == EK::RangeSelect) {
        const auto& select = current->as<slang::ast::RangeSelectExpression>();
        const auto bounds = constantRangeSelectBounds(select);
        if (!bounds || current->type->getBitWidth() != portWidth)
            return std::nullopt;
        std::tie(left, right) = *bounds;
        base = &select.value();
        // A nested slice belongs to the same storage as its enclosing
        // element or field. Keep its offset, including ascending dimensions.
        if (base->kind == EK::MemberAccess || base->kind == EK::ElementSelect || flatPackedArray(*base->type)) {
            const auto width = base->type->getBitWidth();
            const auto whole = resolveWireRange(*base, scopePath, width);
            if (!whole)
                return std::nullopt;
            const auto declared = base->type->getFixedRange();
            const int64_t stride = width / declared.fullWidth();
            const auto step = whole->left >= whole->right ? 1 : -1;
            const auto last = whole->right + step * std::abs(right - declared.right) * stride;
            return WireRange{whole->baseKey, last + step * (int64_t(portWidth) - 1), last, whole->storageOffset};
        }
    } else if (current->kind == EK::ElementSelect) {
        const auto& select = current->as<slang::ast::ElementSelectExpression>();
        const auto* index = select.selector().getConstant();
        if (!index || !*index || !index->isInteger())
            return std::nullopt;
        const auto value = index->integer().as<int64_t>();
        if (!value)
            return std::nullopt;
        // A constant element of an unpacked array is a distinct packed
        // signal, not one bit of the array's flat storage. Use its indexed
        // key and the selected element's own declared range.
        if (!select.value().type->isIntegral()) {
            if (!current->type->isIntegral() || !current->type->hasFixedRange() ||
                current->type->getBitWidth() != portWidth)
                return std::nullopt;
            const auto resolved = resolveExpr(current);
            if (resolved.approximate || resolved.tieOff || resolved.netNames.size() != 1)
                return std::nullopt;
            const auto storage = unpackedOffset(*current);
            if (!storage)
                return std::nullopt;
            const auto range = current->type->getFixedRange();
            const bool flatten = flatPackedArray(*current->type);
            if (range.fullWidth() != portWidth && !flatten)
                return std::nullopt;
            return WireRange{netKeyForExpression(*current, resolved.netNames.front(), resolved.is_absolute, scopePath),
                             flatten ? static_cast<int64_t>(portWidth) - 1 : range.left, flatten ? 0 : range.right,
                             *storage};
        }
        // A single vector uses declared indices, as do its whole-wire and
        // part-select bindings. Only nested packed dimensions need flattening.
        const bool flatVector = select.value().type && select.value().type->isSimpleBitVector() &&
                                (select.value().kind == EK::NamedValue ||
                                 (select.value().kind == EK::ElementSelect && unpackedOffset(select.value())));
        if (select.value().type && select.value().type->isPackedArray() && !flatVector) {
            // Each packed dimension contributes an ordinal offset from its
            // declared right bound. Walk all constant selects so
            // lanes[outer][inner] maps back to the one root packed wire.
            const slang::ast::Expression* packedBase = current;
            uint64_t offset = 0;
            while (packedBase->kind == EK::ElementSelect) {
                const auto& element = packedBase->as<slang::ast::ElementSelectExpression>();
                const auto* selector = element.selector().getConstant();
                if (!selector || !*selector || !selector->isInteger() || !packedBase->type || !element.value().type ||
                    !element.value().type->hasFixedRange())
                    return std::nullopt;
                // Unpacked dimensions select distinct storage objects, not
                // bit positions in one packed wire. Keep their indexed key
                // as the base for the packed offset accumulated so far.
                if (element.value().type->isUnpackedArray())
                    break;
                if (!element.value().type->isPackedArray())
                    return std::nullopt;
                const auto indexValue = selector->integer().as<int64_t>();
                if (!indexValue)
                    return std::nullopt;
                const auto dimension = element.value().type->getFixedRange();
                const uint64_t elementWidth = packedBase->type->getBitWidth();
                if (*indexValue < dimension.lower() || *indexValue > dimension.upper() ||
                    static_cast<uint64_t>(dimension.fullWidth()) * elementWidth != element.value().type->getBitWidth())
                    return std::nullopt;
                offset += static_cast<uint64_t>(std::abs(*indexValue - dimension.right)) * elementWidth;
                packedBase = &element.value();
            }
            const auto storage = unpackedOffset(*packedBase);
            if (!storage || !packedBase->type || !packedBase->type->isIntegral() ||
                current->type->getBitWidth() != portWidth || offset + portWidth > packedBase->type->getBitWidth())
                return std::nullopt;
            const auto resolved = resolveExpr(packedBase);
            if (resolved.approximate || resolved.tieOff || resolved.netNames.size() != 1)
                return std::nullopt;
            return WireRange{
                netKeyForExpression(*packedBase, resolved.netNames.front(), resolved.is_absolute, scopePath),
                static_cast<int64_t>(offset + portWidth - 1), static_cast<int64_t>(offset), *storage};
        }
        if (portWidth != 1)
            return std::nullopt;
        left = right = *value;
        base = &select.value();
    } else {
        if (current->kind != EK::NamedValue && current->kind != EK::MemberAccess &&
            current->kind != EK::HierarchicalValue)
            return std::nullopt;
    }
    if (!base->type || !base->type->isIntegral() || !base->type->hasFixedRange())
        return std::nullopt;
    const auto declared = base->type->getFixedRange();
    const bool flatten = flatPackedArray(*base->type);
    if (declared.fullWidth() != base->type->getBitWidth() && !flatten)
        return std::nullopt;
    if (flatten && (current->kind == EK::RangeSelect || current->kind == EK::ElementSelect))
        return std::nullopt;
    if ((current->kind == EK::RangeSelect || current->kind == EK::ElementSelect) &&
        (std::min(left, right) < declared.lower() || std::max(left, right) > declared.upper()))
        return std::nullopt;
    if (current->kind != EK::RangeSelect && current->kind != EK::ElementSelect) {
        if (base->type->getBitWidth() != portWidth)
            return std::nullopt;
        left = flatten ? static_cast<int64_t>(portWidth) - 1 : declared.left;
        right = flatten ? 0 : declared.right;
    }
    if (base->kind == EK::HierarchicalValue) {
        const auto& symbol = base->as<slang::ast::HierarchicalValueExpression>().symbol;
        auto path = modportInternalAbsPath(symbol);
        if (path.empty())
            path = symbol.getHierarchicalPath();
        if (path.empty())
            return std::nullopt;
        return WireRange{std::move(path), left, right};
    }
    const auto storage = unpackedOffset(*base);
    const auto resolved = resolveExpr(base);
    if (resolved.approximate || resolved.tieOff || resolved.netNames.size() != 1 ||
        (resolved.netNames.front().find('[') != std::string::npos && !storage))
        return std::nullopt;
    return WireRange{netKeyForExpression(*base, resolved.netNames.front(), resolved.is_absolute, scopePath), left,
                     right, storage.value_or(0)};
}

// Each active lane requires its source even if the value changes. A known
// operation can yield no dependencies, e.g. an all-zero AND mask. Only
// nullptr requests the conservative fallback for an unsupported operation.
const slang::ast::Expression* ConnectionExtractor::binaryRanges(const slang::ast::Expression& expr,
                                                                const std::string& scopePath,
                                                                std::vector<Candidate>& ranges) {
    using namespace slang::ast;
    const auto& op = expr.as<BinaryExpression>();
    const auto width = expr.type->getBitWidth();
    if (!width || width > 4096)
        return nullptr;
    const bool invert = op.op == BinaryOperator::BinaryXor || op.op == BinaryOperator::BinaryXnor;
    const bool mask = op.op == BinaryOperator::BinaryAnd || op.op == BinaryOperator::BinaryOr;
    if (!mask && !invert && op.op != BinaryOperator::LogicalShiftLeft && op.op != BinaryOperator::LogicalShiftRight)
        return nullptr;
    auto constant = [](const Expression& expr) -> std::optional<slang::SVInt> {
        const auto& raw = expr.unwrapImplicitConversions();
        if (const auto* literal = raw.as_if<IntegerLiteral>())
            return literal->getValue();
        const auto* value = expr.getConstant();
        if (const auto* ref = raw.as_if<NamedValueExpression>(); ref && ref->symbol.kind == SymbolKind::Parameter)
            value = &ref->symbol.as<ParameterSymbol>().getValue();
        if (value && value->isInteger())
            return value->integer();
        return std::nullopt;
    };
    const auto* data = &op.left();
    auto bits = constant(op.right());
    if (!bits && (mask || invert)) {
        bits = constant(op.left());
        data = &op.right();
    }
    if (!bits || bits->hasUnknown() || !namedBaseSymbol(*data) || data->type->getBitWidth() != width ||
        hasNonIdentityConversion(*data))
        return nullptr;
    const auto source = resolveWireRange(*data, scopePath, width);
    if (!source)
        return nullptr;
    auto emit = [&](uint32_t from, uint32_t to, uint32_t size) {
        auto wire = *source;
        const int64_t step = wire.left >= wire.right ? 1 : -1;
        wire.right += step * from;
        wire.left = wire.right + step * (size - 1);
        ranges.push_back({std::move(wire), to});
    };
    if (invert) {
        emit(0, 0, width);
        return data;
    }
    if (!mask) {
        const auto amount = bits->as<uint32_t>();
        if (!amount)
            return nullptr;
        if (*amount < width) {
            const bool left = op.op == BinaryOperator::LogicalShiftLeft;
            emit(left ? 0 : *amount, left ? *amount : 0, width - *amount);
        }
        return data;
    }

    if (bits->getBitWidth() != width)
        return nullptr;
    const bool pass = op.op == BinaryOperator::BinaryAnd;
    for (uint32_t bit = 0; bit < width;) {
        if (bool((*bits)[int32_t(bit)]) != pass) {
            ++bit;
            continue;
        }
        const auto first = bit++;
        while (bit < width && bool((*bits)[int32_t(bit)]) == pass)
            ++bit;
        emit(first, first, bit - first);
    }
    return data;
}

std::optional<ConnectionExtractor::WireRange> ConnectionExtractor::sourceLane(const Influence& dep,
                                                                              const std::string& scopePath) {
    auto wire = resolveWireRange(*dep.source, scopePath, dep.source->type->getBitWidth());
    if (wire) {
        const int64_t step = wire->left >= wire->right ? 1 : -1;
        wire->right += step * dep.inputBit;
        wire->left = wire->right;
    }
    return wire;
}

// An index can control every bit of the selected word. For a packed
// expression use the output position of each control dependency instead.
bool ConnectionExtractor::recordSelectorLinks(const slang::ast::Expression& expr, const WireRange& target,
                                              const std::string& scopePath, size_t& budget, bool index,
                                              const slang::ast::Symbol* dest) {
    const auto inputs = bitSupport(expr);
    if (!inputs)
        return false;
    const auto width = uint32_t(std::abs(target.left - target.right) + 1);
    std::vector<BitFlowLink> links;
    std::set<std::tuple<std::string, int64_t, uint32_t>> seen;
    for (const auto& dep : *inputs) {
        if (!index && !dep.control)
            continue;
        auto wire = sourceLane(dep, scopePath);
        if (!wire || wire->baseKey == target.baseKey || (!index && dep.outputBit >= width))
            return false;
        const auto first = index ? 0u : dep.outputBit;
        const auto count = index ? width : 1u;
        if (!seen.emplace(wire->baseKey, wire->right, first).second)
            continue;
        if (count > budget - links.size())
            return false;
        for (uint32_t i = 0; i < count; ++i) {
            BitFlowLink link{*wire, target, 0, first + i, 1, true, true, namedBaseSymbol(*dep.source), dest};
            link.control = true;
            links.push_back(std::move(link));
        }
    }
    budget -= links.size();
    bitFlowLinks_.insert(bitFlowLinks_.end(), std::make_move_iterator(links.begin()),
                         std::make_move_iterator(links.end()));
    return true;
}

bool ConnectionExtractor::recordBitFlow(const slang::ast::Expression& lhs, const slang::ast::Expression& rhs,
                                        const std::string& scopePath, bool approximate, bool forceInteresting) {
    constexpr uint32_t kMaxMappedWidth = 4096;
    constexpr size_t kMaxGapExamples = 32;
    bool relevant = false;
    auto visitor = slang::ast::makeVisitor(
        [&](auto& self, const slang::ast::ConcatenationExpression& expr) {
            relevant = true;
            self.visitDefault(expr);
        },
        [&](auto& self, const slang::ast::RangeSelectExpression& expr) {
            relevant = true;
            self.visitDefault(expr);
        },
        [&](auto& self, const slang::ast::ElementSelectExpression& expr) {
            relevant = true;
            self.visitDefault(expr);
        });
    lhs.visit(visitor);
    rhs.visit(visitor);
    const uint32_t lhsWidth = lhs.type ? portWidth(*lhs.type) : 0;
    const uint32_t rhsWidth = rhs.type ? portWidth(*rhs.type) : 0;
    bool gapRecorded = false;
    auto recordGap = [&](std::string_view reason) {
        if (!relevant || gapRecorded || isConstantOnly(&rhs))
            return;
        gapRecorded = true;
        ++graph_.bitFlowGapCount;
        const size_t reasonCount = ++graph_.bitFlowGapReasons[std::string(reason)];
        if (reasonCount <= 4 && graph_.bitFlowGaps.size() < kMaxGapExamples)
            graph_.bitFlowGaps.push_back({scopePath, std::string(reason), lhs.sourceRange.start(), lhsWidth, rhsWidth});
    };
    if (!lhs.type || !rhs.type) {
        recordGap("missing_type");
        return false;
    }
    const auto& value = rhs.unwrapImplicitConversions();
    if (lhs.type->isUnpackedArray() && lhs.type->isEquivalent(*value.type)) {
        const auto sources = arrayWords(value, scopePath);
        const auto targets = arrayWords(lhs, scopePath);
        if (!sources.empty() && sources.size() == targets.size()) {
            const auto width = storageElement(*lhs.type).getBitWidth();
            for (size_t i = 0; i < sources.size(); ++i)
                bitFlowLinks_.push_back({sources[i], targets[i], 0, 0, width, approximate, true, namedBaseSymbol(value),
                                         namedBaseSymbol(lhs)});
            return true;
        }
    }
    if (lhsWidth == 0 || lhsWidth != rhsWidth) {
        recordGap("width_mismatch");
        return false;
    }
    if (lhsWidth > kMaxMappedWidth) {
        recordGap("width_limit");
        return false;
    }

    const size_t firstLink = bitFlowLinks_.size();
    if (!approximate && rhs.kind == slang::ast::ExpressionKind::BinaryOp && !hasNonIdentityConversion(lhs)) {
        std::vector<Candidate> lanes;
        const auto* data = binaryRanges(rhs, scopePath, lanes);
        if (auto dest = data ? resolveWireRange(lhs, scopePath, lhsWidth) : std::nullopt) {
            for (const auto& lane : lanes) {
                bitFlowLinks_.push_back({lane.wire, *dest, 0, lane.offset, lane.width(), true, true,
                                         namedBaseSymbol(*data), namedBaseSymbol(lhs)});
                bitFlowLinks_.back().positionalCoverage = true;
            }
            if (recordTrace_)
                traceLinks_[&rhs] = {firstLink, bitFlowLinks_.size()};
            return true;
        }
    }

    struct Part {
        std::optional<WireRange> wire;
        const slang::ast::Expression* expr = nullptr;
        uint32_t offset = 0;
        uint32_t width = 0;
        bool selected = false;
        bool approximate = false;
        bool transformed = false;
        bool computed = false;
        bool control = false;
        WidthLoss loss = WidthLoss::None;
    };
    auto resolved = [](const Part& part) {
        using namespace slang::ast;
        if (!part.expr)
            return false;
        const auto& value = part.expr->unwrapImplicitConversions();
        const auto* ref = value.as_if<NamedValueExpression>();
        return part.wire || isConstantOnly(&value) || value.kind == ExpressionKind::IntegerLiteral ||
               value.kind == ExpressionKind::UnbasedUnsizedIntegerLiteral ||
               (ref && ref->symbol.kind == SymbolKind::Parameter);
    };
    bool widthChangingConversion = false;
    bool stateChangingConversion = false;
    bool mappedWidthConversion = false;
    bool mappedConditional = false;
    struct ControlDependency {
        const slang::ast::Expression* expr;
        uint32_t offset;
        uint32_t width;
        bool selector = false;
    };
    std::vector<ControlDependency> controls;
    bool mappedSupport = false;
    std::optional<Reads> surrounding;
    size_t carryBudget = 131072; // expanded bit edges across this expression
    auto flatten = [&](auto&& self, const slang::ast::Expression& expr, uint32_t offset, std::vector<Part>& parts,
                       bool sourceSide) -> bool {
        using EK = slang::ast::ExpressionKind;
        const slang::ast::Expression* current = &expr;
        // Use the same right-bound-first offsets as the port bridge.
        // Slang stores a single group for either kind of repeated pattern.
        if (current->type->isUnpackedArray() || current->kind == EK::ReplicatedAssignmentPattern) {
            current = &expr.unwrapImplicitConversions();
            if (!current->type->isEquivalent(*expr.type))
                return false;
            if (const auto operands = positionalParts(*current); !operands.empty()) {
                const auto width = portWidth(*current->type);
                uint32_t copies = 1;
                if (const auto* rep = current->as_if<slang::ast::ReplicatedAssignmentPatternExpression>()) {
                    const auto* count = rep->count().getConstant();
                    if (!count || !count->isInteger())
                        return false;
                    copies = count->integer().as<uint32_t>().value_or(0);
                    if (!copies || copies > width || width > kMaxMappedWidth)
                        return false;
                }
                uint32_t child = offset;
                const auto order = std::views::reverse(svlens::inDeclarationOrder(*current, operands));
                for (uint32_t copy = 0; copy < copies; ++copy)
                    for (const auto* item : order) {
                        if (!item || !item->type || !self(self, *item, child, parts, sourceSide))
                            return false;
                        child += portWidth(*item->type);
                    }
                return child == offset + width;
            }
            auto words = arrayWords(*current, scopePath);
            const auto width = storageElement(*current->type).getBitWidth();
            for (auto& word : words) {
                parts.push_back({std::move(word), current, offset, width, true});
                offset += width;
            }
            return !words.empty();
        }
        // Constants carry no signal dependency, including harmless promotion
        // of a binary literal into a four-state ternary arm. Do not discard
        // the other arm's real data / X propagation because of that promotion.
        if (sourceSide && current->type && current->type->isIntegral() && isConstantOnly(current)) {
            parts.push_back({std::nullopt, current, offset, current->type->getBitWidth(), false});
            return true;
        }
        if (sourceSide && (expr.kind == EK::UnaryOp || expr.kind == EK::Conversion || expr.kind == EK::Call)) {
            const auto transformed = transformedOperand(expr);
            if (transformed) {
                const auto& signal = transformed->signal;
                const uint32_t width = signal.type->getBitWidth();
                if (auto wire = resolveWireRange(signal, scopePath, width)) {
                    parts.push_back({*wire, &signal, offset, width, true, false, true});
                    if (transformed->signExtend) {
                        wire->right = wire->left;
                        for (uint32_t bit = width; bit < expr.type->getBitWidth(); ++bit)
                            parts.push_back({*wire, &signal, offset + bit, 1, true, false, true});
                    }
                    return true;
                }
            }
        }
        const auto& raw = expr.unwrapImplicitConversions();
        const auto* range = raw.as_if<slang::ast::RangeSelectExpression>();
        const auto* element = raw.as_if<slang::ast::ElementSelectExpression>();
        const bool dynamic =
            (range && !isConstantOnly(&range->left())) || (element && !isConstantOnly(&element->selector()));
        // Inspect through casts to choose the evaluator, but pass it the
        // original expression so intermediate truncations remain visible.
        const auto* operation = &raw;
        while (const auto* cast = operation->as_if<slang::ast::ConversionExpression>())
            operation = &cast->operand();
        if (sourceSide && !approximate &&
            (dynamic || operation->kind == EK::BinaryOp || operation->kind == EK::ConditionalOp ||
             operation->kind == EK::UnaryOp || (raw.kind == EK::Conversion && operation->kind == EK::Call))) {
            if (&expr != &rhs && !surrounding)
                surrounding = expressionReads(rhs);
            if (const auto dependencies = bitSupport(expr, nullptr, surrounding ? &*surrounding : nullptr)) {
                for (const auto& dep : *dependencies) {
                    auto wire = sourceLane(dep, scopePath);
                    if (!wire)
                        return false;
                    parts.push_back({*wire, dep.source, offset + dep.outputBit, 1, true, dynamic && !dep.control, false,
                                     true, dep.control});
                }
                mappedSupport = true;
                return true;
            }
            // A wide pair of bitwise operands still has a positional
            // mapping even when the decision diagram exceeds its budget.
            if (const auto* op = raw.as_if<slang::ast::BinaryExpression>();
                op && expr.type->getBitWidth() == raw.type->getBitWidth()) {
                using BO = slang::ast::BinaryOperator;
                const auto width = raw.type->getBitWidth();
                if ((op->op == BO::BinaryAnd || op->op == BO::BinaryOr || op->op == BO::BinaryXor ||
                     op->op == BO::BinaryXnor) &&
                    !hasNonIdentityConversion(op->left()) && !hasNonIdentityConversion(op->right())) {
                    auto left = resolveWireRange(op->left(), scopePath, width);
                    auto right = resolveWireRange(op->right(), scopePath, width);
                    if (left && right) {
                        parts.push_back({*left, &op->left(), offset, width, true, false, false, true});
                        parts.push_back({*right, &op->right(), offset, width, true, false, false, true});
                        return true;
                    }
                }
                relevant = true;
            }
        }
        while (current->kind == EK::Conversion) {
            const auto& conversion = current->as<slang::ast::ConversionExpression>();
            const auto& operand = conversion.operand();
            if (!operand.type || !current->type) {
                widthChangingConversion = true;
                return false;
            }
            const auto fromWidth = operand.type->getBitWidth();
            const auto toWidth = current->type->getBitWidth();
            if (operand.type->isFourState() != current->type->isFourState()) {
                stateChangingConversion = true;
                return false;
            }
            if (fromWidth != toWidth) {
                const bool simpleOperand = operand.kind == EK::NamedValue || operand.kind == EK::HierarchicalValue ||
                                           operand.kind == EK::MemberAccess || operand.kind == EK::RangeSelect ||
                                           operand.kind == EK::ElementSelect;
                const bool unsignedConcat = operand.kind == EK::Concatenation && !operand.type->isSigned();
                const bool implicit = conversion.conversionKind == slang::ast::ConversionKind::Implicit ||
                                      conversion.conversionKind == slang::ast::ConversionKind::Propagated;
                // Narrowing the result keeps the low carry prefixes. Clip
                // after projection so a discarded bit cannot feed a neighbor.
                const bool narrowSum = implicit && fromWidth > toWidth && operand.kind == EK::BinaryOp &&
                                       svlens::hasCarryPrefix(operand.as<slang::ast::BinaryExpression>());
                // An explicit size cast preserves the operand's signedness;
                // type/sign casts that change it are not positional width mapping.
                const bool explicitSize = conversion.conversionKind == slang::ast::ConversionKind::Explicit &&
                                          operand.type->isSigned() == current->type->isSigned();
                if (!sourceSide || (!implicit && !explicitSize) || (!simpleOperand && !unsignedConcat && !narrowSum) ||
                    fromWidth == 0 || toWidth == 0 || fromWidth > kMaxMappedWidth || !operand.type->isIntegral() ||
                    !current->type->isIntegral() || operand.type->isFourState() != current->type->isFourState()) {
                    widthChangingConversion = true;
                    return false;
                }
                const uint32_t copiedWidth = std::min(fromWidth, toWidth);
                if (unsignedConcat || narrowSum) {
                    std::vector<Part> operands;
                    const size_t before = controls.size();
                    if (!self(self, operand, 0, operands, true)) {
                        widthChangingConversion = true;
                        return false;
                    }
                    // Rebase the surviving selects together with their data.
                    // A discarded arm cannot control a neighboring field.
                    size_t keep = before;
                    for (size_t i = before; i < controls.size(); ++i) {
                        auto control = controls[i];
                        if (control.offset >= copiedWidth)
                            continue;
                        control.width = std::min(control.width, copiedWidth - control.offset);
                        control.offset += offset;
                        controls[keep++] = control;
                    }
                    controls.resize(keep);
                    for (auto& part : operands) {
                        if (part.offset >= copiedWidth)
                            continue;
                        part.width = std::min(part.width, copiedWidth - part.offset);
                        part.offset += offset;
                        parts.push_back(std::move(part));
                    }
                    mappedWidthConversion = true;
                    return true;
                }
                auto wire = resolveWireRange(operand, scopePath, fromWidth);
                if (!wire) {
                    widthChangingConversion = true;
                    return false;
                }
                parts.push_back({*wire, &operand, offset, copiedWidth, false});
                // A selected field or a split assignment intentionally observes
                // only part of the bus. Require a conversion of the whole value.
                if (fromWidth > toWidth && (operand.kind == EK::NamedValue || operand.kind == EK::HierarchicalValue)) {
                    if (explicitSize)
                        parts.back().loss = WidthLoss::Cast;
                    else if (&expr == &rhs && lhs.kind == EK::NamedValue)
                        parts.back().loss = WidthLoss::Net;
                }
                if (operand.type->isSigned() && toWidth > fromWidth) {
                    WireRange signBit{wire->baseKey, wire->left, wire->left};
                    for (uint32_t bit = fromWidth; bit < toWidth; ++bit)
                        parts.push_back({signBit, &operand, offset + bit, 1, false});
                }
                mappedWidthConversion = true;
                return true;
            }
            current = &operand;
        }
        if (sourceSide && current->kind == EK::UnaryOp) {
            const auto& op = current->as<slang::ast::UnaryExpression>();
            const auto& data = op.operand();
            const auto width = current->type->getBitWidth();
            if (op.op == slang::ast::UnaryOperator::BitwiseNot && data.type->getBitWidth() == width &&
                !hasNonIdentityConversion(data)) {
                if (auto wire = resolveWireRange(data, scopePath, width)) {
                    parts.push_back({*wire, &data, offset, width, true, false, true});
                    return true;
                }
            }
        }
        if (sourceSide && current->kind == EK::Replication) {
            const auto& block = current->as<slang::ast::ReplicationExpression>().concat();
            const uint32_t total = current->type->getBitWidth();
            const uint32_t width = block.type->getBitWidth();
            if (!total)
                return true;
            if (!width || total % width || total > kMaxMappedWidth)
                return false;
            // Resolve one pattern, then repeat its positions. Never multiply
            // a runtime selector's candidate set by the repetition count.
            std::vector<Part> pattern;
            const auto before = controls.size();
            if (!self(self, block, 0, pattern, true))
                return false;
            if (controls.size() == before && pattern.size() <= width &&
                std::ranges::none_of(pattern, &Part::approximate)) {
                for (uint32_t pos = 0; pos < total; pos += width) {
                    for (auto part : pattern) {
                        part.offset += offset + pos;
                        parts.push_back(std::move(part));
                    }
                }
                return true;
            }
            controls.resize(before);
        }
        if (!current->type || current->type->getBitWidth() == 0)
            return false;
        if (sourceSide && current->kind == EK::BinaryOp) {
            const auto& op = current->as<slang::ast::BinaryExpression>();
            const auto width = svlens::hasCarryPrefix(op) ? svlens::liveSumWidth(op) : 0;
            if (width && op.type->getBitWidth() <= kMaxMappedWidth && width <= carryBudget) {
                const size_t before = controls.size();
                std::vector<Part> operands;
                if (self(self, op.left(), 0, operands, true) && self(self, op.right(), 0, operands, true) &&
                    controls.size() == before && std::ranges::all_of(operands, [&](const Part& p) {
                        return !p.approximate && !p.computed && resolved(p);
                    })) {
                    auto knownBits = [&](const slang::ast::Expression& arg) {
                        std::vector<int8_t> bits(arg.type->getBitWidth(), -1);
                        const auto& base = arg.unwrapImplicitConversions();
                        if (auto* ref = base.as_if<slang::ast::NamedValueExpression>()) {
                            const auto* actual = inputBinding(ref->symbol);
                            const auto n = base.type->getBitWidth();
                            if (actual && n <= bits.size() && actual->type->getBitWidth() == n && allWireUses(base))
                                literalBits(*actual, std::span(bits).first(n));
                        } else {
                            literalBits(arg, bits);
                        }
                        return bits;
                    };
                    const auto a = knownBits(op.left());
                    const auto b = knownBits(op.right());
                    const bool add = op.op == slang::ast::BinaryOperator::Add;
                    // Carry is majority(a, b, carry), borrow is majority(~a, b, borrow).
                    // A fixed output starts a new independent segment.
                    std::vector<uint32_t> ends;
                    int carry = 0;
                    for (uint32_t i = 0; i + 1 < width; ++i) {
                        const int x = add || a[i] < 0 ? a[i] : 1 - a[i];
                        if (x == b[i])
                            carry = x;
                        else if (carry != x && carry != b[i])
                            carry = -1;
                        if (carry >= 0)
                            ends.push_back(i + 1);
                    }
                    ends.push_back(width);
                    const auto start = parts.size();
                    for (const auto& operand : operands) {
                        if (!operand.wire)
                            continue;
                        auto lo = operand.offset;
                        const auto limit = std::min(width, lo + operand.width);
                        auto end = std::upper_bound(ends.begin(), ends.end(), lo);
                        while (lo < limit) {
                            auto part = operand;
                            part.computed = part.selected = true;
                            const int64_t step = part.wire->left >= part.wire->right ? 1 : -1;
                            part.wire->right += step * (lo - operand.offset);
                            part.width = std::min(*end, limit) - lo;
                            for (auto pos = lo; pos < *end; ++pos) {
                                part.offset = offset + pos;
                                part.width = std::min(part.width, *end - pos);
                                if (part.width > carryBudget) {
                                    // Never publish a partial prefix when the budget runs out.
                                    parts.resize(start);
                                    controls.resize(before);
                                    return false;
                                }
                                carryBudget -= part.width;
                                parts.push_back(part);
                            }
                            lo = *end++;
                        }
                    }
                    return true;
                }
                controls.resize(before);
            }
        }
        if (sourceSide && current->kind == EK::Call && current->type->isIntegral()) {
            const auto& call = current->as<slang::ast::CallExpression>();
            const auto args = call.arguments();
            if (!call.isSystemCall() && args.size() == 1 && args.front() && args.front()->type->isStruct() &&
                args.front()->type->isIntegral()) {
                relevant = true;
                const auto& actual = *args.front();
                const auto width = actual.type->getBitWidth();
                const auto copies = sv_cdccheck::packedProjection(call);
                if (!copies.empty() && width <= kMaxMappedWidth) {
                    if (const auto wire = resolveWireRange(actual, scopePath, width)) {
                        const auto step = wire->left >= wire->right ? 1 : -1;
                        for (const auto& copy : copies) {
                            auto field = *wire;
                            field.right += step * copy.from;
                            field.left = field.right + step * (copy.width - 1);
                            parts.push_back(
                                {std::move(field), &actual, offset + uint32_t(copy.to), uint32_t(copy.width), true});
                        }
                        return true;
                    }
                }
                recordGap(copies.empty() ? "unresolved_packed_function" : "unresolved_source_range");
            }
        }
        if (sourceSide && current->kind == EK::Call &&
            scalarBinaryFunction(current->as<slang::ast::CallExpression>())) {
            const auto start = parts.size();
            for (const auto* argument : current->as<slang::ast::CallExpression>().arguments()) {
                if (!self(self, *argument, offset, parts, true))
                    return false;
            }
            for (size_t i = start; i < parts.size(); ++i)
                parts[i].computed = true;
            return true;
        }
        if (current->kind == EK::ConditionalOp) {
            if (!sourceSide)
                return false;
            const auto& conditional = current->as<slang::ast::ConditionalExpression>();
            if (const auto* known = conditional.knownSide())
                return self(self, *known, offset, parts, sourceSide);
            if (!conditional.left().type || !conditional.right().type ||
                conditional.left().type->getBitWidth() != current->type->getBitWidth() ||
                conditional.right().type->getBitWidth() != current->type->getBitWidth())
                return false;
            mappedConditional = true;
            for (const auto& condition : conditional.conditions)
                controls.push_back({condition.expr, offset, current->type->getBitWidth()});
            const size_t leftStart = parts.size();
            if (!self(self, conditional.left(), offset, parts, sourceSide))
                return false;
            for (size_t i = leftStart; i < parts.size(); ++i)
                parts[i].approximate = true;
            const size_t rightStart = parts.size();
            if (!self(self, conditional.right(), offset, parts, sourceSide))
                return false;
            for (size_t i = rightStart; i < parts.size(); ++i)
                parts[i].approximate = true;
            return true;
        }
        if (const auto operands = packedParts(*current); !operands.empty()) {
            uint32_t childOffset = offset;
            for (const auto* operand : std::views::reverse(svlens::inDeclarationOrder(*current, operands))) {
                if (!operand || !operand->type || !self(self, *operand, childOffset, parts, sourceSide))
                    return false;
                childOffset += operand->type->getBitWidth();
            }
            return true;
        }
        const auto width = current->type->getBitWidth();
        auto wire = resolveWireRange(*current, scopePath, width);
        if (!wire) {
            auto candidates = runtimeRanges(*current, scopePath);
            if (!candidates.empty()) {
                for (auto& candidate : candidates)
                    parts.push_back(
                        {candidate.wire, current, offset + candidate.offset, candidate.width(), true, true});
                for (const auto* selector : runtimeSelectors(*current))
                    controls.push_back({selector, offset, width, true});
                return true;
            }
        }
        bool selected = current->kind == EK::RangeSelect || current->kind == EK::ElementSelect;
        if (!selected && wire && current->kind == EK::MemberAccess) {
            const auto resolved = resolveExpr(current);
            if (!resolved.approximate && resolved.netNames.size() == 1)
                selected = wire->baseKey !=
                           netKeyForExpression(*current, resolved.netNames.front(), resolved.is_absolute, scopePath);
        }
        parts.push_back({std::move(wire), current, offset, width, selected});
        return true;
    };

    std::vector<Part> targets;
    std::vector<Part> sources;
    if (!flatten(flatten, lhs, 0, targets, false) || !flatten(flatten, rhs, 0, sources, true)) {
        recordGap(stateChangingConversion   ? "state_changing_conversion"
                  : widthChangingConversion ? "width_changing_conversion"
                                            : "unflattenable_expression");
        return false;
    }
    // Do not build an unbounded cross product for a[i] = b[j].
    if (!targets.empty() && sources.size() > 65536 / targets.size() && targets.size() > 1 &&
        std::ranges::any_of(targets, [](const auto& target) { return target.approximate; })) {
        recordGap("candidate_limit");
        return false;
    }
    bool interesting = forceInteresting || mappedWidthConversion || mappedConditional || targets.size() > 1 ||
                       sources.size() > 1 || lhs.kind == slang::ast::ExpressionKind::Concatenation ||
                       rhs.kind == slang::ast::ExpressionKind::Concatenation;
    for (const auto& part : targets)
        interesting |= part.selected;
    for (const auto& part : sources)
        interesting |= part.selected;

    // Port bridges follow bit links. A key-only selector dependency stops
    // at the child when the index is assembled from separate driver pins.
    bool controlsMapped = true;
    size_t controlBudget = 4096;
    auto affectedBits = [](const Part& target, uint32_t begin, uint32_t end) {
        auto affected = *target.wire;
        const int64_t step = affected.left >= affected.right ? 1 : -1;
        affected.left = affected.right + step * (end - target.offset - 1);
        affected.right += step * (begin - target.offset);
        return affected;
    };
    for (const auto& target : targets) {
        if (!target.wire)
            continue;
        for (const auto& control : controls) {
            const auto begin = std::max(target.offset, control.offset);
            const auto end = std::min(target.offset + target.width, control.offset + control.width);
            if (begin >= end)
                continue;
            const auto width = control.expr->type->getBitWidth();
            const auto wire = resolveWireRange(*control.expr, scopePath, width);
            if (wire && width && width <= controlBudget / (end - begin) && !hasNonIdentityConversion(*control.expr) &&
                namedBaseSymbol(*control.expr) && wire->baseKey != target.wire->baseKey) {
                controlBudget -= width * (end - begin);
                for (uint32_t bit = 0; bit < width; ++bit) {
                    for (auto pos = begin; pos < end; ++pos) {
                        BitFlowLink link{*wire,
                                         *target.wire,
                                         bit,
                                         pos - target.offset,
                                         1,
                                         true,
                                         true,
                                         namedBaseSymbol(*control.expr),
                                         namedBaseSymbol(*target.expr)};
                        link.control = true;
                        bitFlowLinks_.push_back(std::move(link));
                    }
                }
            } else if (control.selector &&
                       recordSelectorLinks(*control.expr, affectedBits(target, begin, end), scopePath, controlBudget,
                                           true, namedBaseSymbol(*target.expr))) {
                continue;
            } else {
                controlsMapped = false;
            }
            std::vector<std::string> refs;
            collectDependencyKeys(*control.expr, scopePath, refs);
            for (const auto& ref : refs) {
                if (ref == target.wire->baseKey)
                    continue;
                if (control.selector || target.approximate)
                    selectorTargets_.emplace_back(ref, affectedBits(target, begin, end));
                else
                    proceduralDependencies_.emplace_back(ref, target.wire->baseKey);
            }
        }
    }

    bool emitted = false;
    for (const auto& target : targets) {
        if (!target.wire) {
            recordGap("unresolved_destination_range");
            continue;
        }
        for (const auto& source : sources) {
            const auto low = std::max(target.offset, source.offset);
            const auto high = std::min(target.offset + target.width, source.offset + source.width);
            if (low >= high)
                continue;
            if (!source.wire) {
                std::vector<std::string> refs;
                if (source.expr)
                    collectDependencyKeys(*source.expr, scopePath, refs);
                // An unsized literal can lack a cached constant value even
                // though it has no signal dependency. Do not count tie-offs
                // as missing source connectivity.
                if (!refs.empty()) {
                    recordGap(source.selected ? "unresolved_source_range" : "nonstructural_source");
                }
                // A known write index says nothing about the completeness
                // of the data expression. Retain unsupported arms separately.
                if (target.approximate) {
                    for (const auto& ref : refs) {
                        if (ref != target.wire->baseKey)
                            selectorTargets_.emplace_back(ref, affectedBits(target, low, high));
                    }
                } else if (interesting && !target.selected) {
                    for (const auto& ref : refs) {
                        if (ref != target.wire->baseKey)
                            proceduralDependencies_.emplace_back(ref, target.wire->baseKey);
                    }
                    emitted |= !refs.empty();
                }
                continue;
            }
            // Each transformed lane needs its driver, but never
            // establishes an identity copy for a required SGDC path.
            const bool uncertain = approximate || source.approximate || target.approximate || source.computed;
            bitFlowLinks_.push_back({*source.wire, *target.wire, low - source.offset, low - target.offset, high - low,
                                     uncertain || source.transformed, interesting, namedBaseSymbol(*source.expr),
                                     namedBaseSymbol(*target.expr),
                                     source.approximate && !mappedConditional && !target.approximate,
                                     source.transformed && !uncertain, source.control});
            if (!uncertain && !source.transformed && low == source.offset && high - low == source.width)
                bitFlowLinks_.back().loss = source.loss;
            // A whole unpacked-array port binds at the array key, while an
            // exact element link uses its indexed key. Keep the coarse array
            // dependency so an aggregate port driver is not disconnected
            // when one of its elements is copied into a scalar signal.
            if (source.expr && source.expr->kind == slang::ast::ExpressionKind::ElementSelect) {
                const auto& select = source.expr->as<slang::ast::ElementSelectExpression>();
                if (!select.value().type->isIntegral()) {
                    std::vector<std::string> refs;
                    collectDependencyKeys(select.value(), scopePath, refs);
                    for (const auto& ref : refs) {
                        if (ref != target.wire->baseKey)
                            proceduralDependencies_.emplace_back(ref, target.wire->baseKey);
                    }
                }
            }
            emitted = true;
        }
    }
    // A partial list is useful for the report, but cannot exclude paths
    // in either trace direction. Every missing lane must be a known tie.
    if (recordTrace_ && targets.size() == 1 && targets.front().wire && !targets.front().approximate && controlsMapped &&
        std::ranges::all_of(sources, resolved))
        traceLinks_[&rhs] = {firstLink, bitFlowLinks_.size()};
    return emitted || (mappedSupport && sources.empty());
}

ConnectionGraph ConnectionExtractor::extract() {
    graph_ = ConnectionGraph{};
    pathLanes_.clear();
    graph_.topModule = topModule_;
    activeDrives_.clear();
    guardedOutputs_.clear();
    wireUses_.reset();
    supportWork_ = 0;
    wireAssignments_.clear();
    drivenInputs_.clear();
    arrayBindings_.clear();
    partialInputDrivers_.clear();
    netMap_.clear();
    unreadCandidates_.clear();
    localReads_.clear();
    rangeBindings_.clear();
    selectorTargets_.clear();
    captureInputs_.clear();
    bitFlowLinks_.clear();
    traceLinks_.clear();
    traceBlocks_.clear();
    outputCopies_.clear();
    loopWrites_.clear();
    netAliases_.clear();
    proceduralDependencies_.clear();
    portSummaries_.clear();
    portDependencyWork_ = 0;
    traceWork_ = 0;

    auto& root = compilation_.getRoot();

    // Find the requested top-level instance
    const slang::ast::InstanceSymbol* topInst = nullptr;
    for (auto inst : root.topInstances) {
        if (inst->name == topModule_) {
            topInst = inst;
            break;
        }
    }

    if (!topInst)
        return graph_;

    // Round 37: emit the TOP module's own ports into allPorts so the
    // ConventionChecker can validate top-level port naming. Child
    // instance ports are added by processChildInstance during the
    // descent. Without this loop, a single-module top is invisible
    // to convention checks.
    std::string topPath(topInst->name);
    for (auto* port_member : topInst->body.getPortList()) {
        if (!port_member) continue;
        if (port_member->kind != slang::ast::SymbolKind::Port &&
            port_member->kind != slang::ast::SymbolKind::InterfacePort)
            continue;
        PortInfo pinfo;
        pinfo.instancePath = topPath;
        pinfo.portName = std::string(port_member->name);
        pinfo.location = port_member->location;
        if (port_member->kind == slang::ast::SymbolKind::Port) {
            auto& port = port_member->as<slang::ast::PortSymbol>();
            if (port.direction == slang::ast::ArgumentDirection::In && port.internalSymbol)
                drivenInputs_.insert(port.internalSymbol);
            auto& portType = port.getType();
            pinfo.direction = port.direction;
            pinfo.width = portWidth(portType);
            pinfo.isSigned = portType.isSigned();
        } else {
            pinfo.direction = slang::ast::ArgumentDirection::InOut;
            pinfo.width = 0;
            pinfo.isSigned = false;
        }
        graph_.allPorts.push_back(pinfo);
    }

    traceHierarchicalRefs_.clear();
    if (recordTrace_) {
        // A force or assignment in another instance can bypass the local FF.
        auto refs = slang::ast::makeVisitor([&](auto&, const slang::ast::HierarchicalValueExpression& ref) {
            traceHierarchicalRefs_.insert(&ref.symbol);
        });
        topInst->body.visit(refs);
    }
    visitInstance(*topInst, topPath);
    findDriverConflicts();
    if (!pathLanes_.empty()) {
        // A packed net used exclusively for fixed scalar pin bindings
        // behaves like separate wires. Reject any other reference before
        // letting the ordinary SGDC driver and alias checks see a lane.
        using namespace slang::ast;
        std::unordered_set<const Expression*> pins;
        for (const auto& [_, lanes] : pathLanes_)
            for (const auto& lane : lanes)
                pins.insert(lane.base);
        auto otherUse = makeVisitor([&](auto&, const ValueExpressionBase& ref) {
            if (!pins.contains(&ref))
                pathLanes_.erase(&ref.symbol);
        });
        topInst->body.visit(otherUse);
        for (const auto& [symbol, lanes] : pathLanes_) {
            const auto path = symbol->getHierarchicalPath();
            if (graph_.driverConflicts.contains(path) || graph_.pathAssignments.contains(path))
                continue;
            // An input net driven from inside a child can back-drive
            // the shared wire even when driver diagnostics are disabled.
            if (std::ranges::any_of(
                    lanes, [&](const LanePin& pin) { return pin.input && graph_.pathAssignments.contains(pin.port); }))
                continue;
            for (const auto& lane : lanes)
                graph_.pathBindings.emplace(lane.port, fmt::format("{}[{}]", path, lane.index));
        }
    }
    if (!unreadCandidates_.empty()) {
        // Only the output's own binding is exempt. Any other reference,
        // including one bit, an alias or a hierarchical tap, disqualifies it.
        using namespace slang::ast;
        auto input = makeVisitor([&](auto&, const ValueExpressionBase& ref) {
            const auto it = unreadCandidates_.find(&ref.symbol);
            if (it != unreadCandidates_.end() && !it->second.target)
                unreadCandidates_.erase(it);
        });
        auto visitDisable = [&](const Scope& scope) {
            // Slang stores default disable iff outside the assertion tree.
            if (recordUnreadInputs_) {
                if (const auto* guard = compilation_.getDefaultDisable(scope))
                    guard->visit(input);
            }
        };
        auto visitor = makeVisitor(
            [&](auto& v, const InstanceBodySymbol& body) {
                visitDisable(body);
                v.visitDefault(body);
            },
            [&](auto& v, const GenerateBlockSymbol& block) {
                if (!block.isUninstantiated) {
                    visitDisable(block);
                    v.visitDefault(block);
                }
            },
            [&](auto&, const UninstantiatedDefSymbol& unknown) {
                // Unresolved port expressions are outside the default visitor.
                // Their direction is unknown, so keep input references conservative.
                if (!recordUnreadInputs_)
                    return;
                for (const auto* port : unknown.getPortConnections())
                    port->visit(input);

                // Slang cannot expand .* without a definition. Only a visible
                // local input without an explicit connection can match it.
                using namespace slang::syntax;
                const auto* syntax = unknown.getSyntax();
                const auto* scope = unknown.getParentScope();
                const auto* body = scope ? scope->getContainingInstance() : nullptr;
                if (!body || !syntax || syntax->kind != SyntaxKind::HierarchicalInstance)
                    return;
                for (auto* conn : syntax->as<HierarchicalInstanceSyntax>().connections) {
                    if (conn->kind != SyntaxKind::WildcardPortConnection)
                        continue;
                    const auto names = unknown.getPortNames();
                    for (const auto* port : body->getPortList()) {
                        if (!port || port->kind != SymbolKind::Port)
                            continue;
                        const auto* symbol = port->as<PortSymbol>().internalSymbol;
                        if (!symbol || std::ranges::find(names, symbol->name) != names.end())
                            continue;
                        auto* visible = scope;
                        while (visible && visible != body && !visible->find(symbol->name))
                            visible = visible->asSymbol().getParentScope();
                        if (visible == body)
                            unreadCandidates_.erase(symbol);
                    }
                    break;
                }
            },
            [&](auto&, const ValueExpressionBase& expr) {
                const auto it = unreadCandidates_.find(&expr.symbol);
                if (it != unreadCandidates_.end() && it->second.target != &expr)
                    unreadCandidates_.erase(it);
            });
        topInst->body.visit(visitor);
        for (const auto& [symbol, binding] : unreadCandidates_) {
            if (binding.target)
                graph_.unreadOutputs.emplace(binding.port, symbol->getHierarchicalPath());
            else
                graph_.unreadInputs.insert(binding.port);
        }
    }
    findUndrivenBits(*topInst);
    resolveConnections();

    // Round 39 US-39C/US-39D: syntax-tree scan for patterns that are
    // normalised away during elaboration (wildcard `.*` port connections
    // and bare integer literals without explicit width specifiers).
    // Pass topModule_ so the scanner restricts itself to the module
    // hierarchy rooted at the requested top, ignoring sibling modules.
    StyleSyntaxScanner::scan(compilation_, topModule_, graph_);

    return graph_;
}

void ConnectionExtractor::visitInstance(const slang::ast::InstanceSymbol& instance,
                                        const std::string& parentPath) {
    // Respect maxDepth: instanceDepth is 0-based for top
    if (maxDepth_ >= 0 && static_cast<int>(instance.instanceDepth) > maxDepth_)
        return;

    if (recordUnreadInputs_) {
        using namespace slang::ast;
        for (const auto* member : instance.body.getPortList()) {
            if (!member || member->kind != SymbolKind::Port)
                continue;
            const auto& port = member->as<PortSymbol>();
            const auto* symbol = port.internalSymbol;
            if (port.direction != ArgumentDirection::In || !symbol || !port.getType().isIntegral() ||
                (symbol->kind != SymbolKind::Net && symbol->kind != SymbolKind::Variable))
                continue;
            // A shared internal symbol cannot be attributed to just one public port.
            const auto* ref = symbol->as<ValueSymbol>().getFirstPortBackref();
            if (ref && !ref->getNextBackreference() && ref->port == &port)
                unreadCandidates_.emplace(symbol, UnreadBinding{nullptr, parentPath + "." + std::string(port.name)});
        }
    }
    if (captureDeclarations_)
        graph_.modules.push_back(
            {parentPath, std::string(instance.getDefinition().name), instance.getDefinition().location});

    // Round 39 US-39B: save and reset the per-module _q/_d buckets so
    // each module instance has an isolated view. After visitScope
    // returns we compute the difference and emit MissingDSuffix
    // observations, then restore the caller's buckets.
    auto saved_q = std::move(registered_q_bases_);
    auto saved_d = std::move(combinational_d_bases_);
    bool saved_comb = has_comb_context_;
    auto saved_arrayFacts = std::move(arrayFacts_);
    registered_q_bases_.clear();
    combinational_d_bases_.clear();
    has_comb_context_ = false;
    arrayFacts_.clear();

    visitScope(instance.body, parentPath);

    // Synthesizability latch-inference verdict (primary rule). Flag an
    // unpacked array that is (a) variable-index partial-written in a
    // clocked block, (b) NOT given a full next-state in that block, and
    // (c) read combinationally -> DC infers a latch/memory (ELAB-978).
    // The full-write discriminator keeps a proper RAM (registered read,
    // no comb read) and an explicit default-hold+overwrite register file
    // clean.
    for (const auto& [arrName, fact] : arrayFacts_) {
        if (fact.clockedVarIdxPartialWrite && fact.combRead && !fact.clockedFullWrite) {
            SynthRisk risk;
            risk.kind = SynthRisk::Kind::RegfileLatchInference;
            risk.scopePath = parentPath;
            risk.signal = arrName;
            risk.isError = true;
            risk.location = fact.partialWriteLoc;
            risk.lineNumber = fact.partialWriteLine;
            risk.columnNumber = fact.partialWriteCol;
            if (!risk.location.valid())
                populateLineColumn(risk);
            risk.detail = fmt::format("array '{}' is variable-index partial-written in a clocked block and read "
                                      "combinationally -> DC infers a latch/memory (ELAB-978); drive the full "
                                      "next-state explicitly (default-hold + overwrite) or use a proper RAM macro.",
                                      arrName);
            graph_.synthRisks.push_back(std::move(risk));
        }
    }

    // Emit one INFO per _q base that has no matching _d driver.
    // Conservative skip: only emit when the module has at least one
    // always_comb or continuous assign (has_comb_context_). Purely
    // registered modules (FSM, pipeline with no comb block) are
    // skipped to avoid false positives.
    if (!registered_q_bases_.empty() && has_comb_context_) {
        for (const auto& base : registered_q_bases_) {
            if (combinational_d_bases_.count(base) == 0) {
                StyleObservation obs;
                obs.kind = StyleObservation::Kind::MissingDSuffix;
                obs.scopePath = parentPath;
                obs.name = base + "_q";
                obs.location = instance.location;
                populateLineColumn(obs);
                obs.detail = fmt::format(
                    "always_ff register '{}' has no matching combinational "
                    "input '{}' (lowRISC requires `<base>_d` -> `<base>_q` "
                    "pairing)",
                    base + "_q", base + "_d");
                graph_.styleObservations.push_back(std::move(obs));
            }
        }
    }

    registered_q_bases_ = std::move(saved_q);
    combinational_d_bases_ = std::move(saved_d);
    has_comb_context_ = saved_comb;
    arrayFacts_ = std::move(saved_arrayFacts);
}

void ConnectionExtractor::visitScope(const slang::ast::Scope& scope,
                                      const std::string& scopePath) {
    for (const auto& member : sv_cdccheck::instanceMembers(scope)) {
        if (captureDeclarations_ &&
            (member.kind == slang::ast::SymbolKind::Net || member.kind == slang::ast::SymbolKind::Variable))
            graph_.signals.push_back({scopePath, std::string(member.name), member.location});
        switch (member.kind) {
            case slang::ast::SymbolKind::Instance:
                processChildInstance(member.as<slang::ast::InstanceSymbol>(), scopePath);
                break;
            case slang::ast::SymbolKind::ContinuousAssign:
                if (const auto& expr = member.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
                    expr.kind == slang::ast::ExpressionKind::Assignment) {
                    const auto& assign = expr.as<slang::ast::AssignmentExpression>();
                    processContinuousAssign(assign.left(), assign.right(), scopePath);
                }
                break;
            case slang::ast::SymbolKind::ProceduralBlock:
                processProceduralBlock(member.as<slang::ast::ProceduralBlockSymbol>(), scopePath);
                break;
            case slang::ast::SymbolKind::Parameter: {
                // Round 38 US-38D: capture name + location for the
                // ConventionChecker's parameter_case_pattern regex.
                auto& p = member.as<slang::ast::ParameterSymbol>();
                DeclarationCapture cap;
                cap.scopePath = scopePath;
                cap.name = std::string(p.name);
                cap.location = p.location;
                graph_.parameters.push_back(std::move(cap));
                break;
            }
            case slang::ast::SymbolKind::TypeAlias: {
                // Round 38 US-38E: capture typedef declarations for
                // the typedef_suffix_pattern regex.
                DeclarationCapture cap;
                cap.scopePath = scopePath;
                cap.name = std::string(member.name);
                cap.location = member.location;
                graph_.typedefs.push_back(std::move(cap));
                break;
            }
            case slang::ast::SymbolKind::Variable:
            case slang::ast::SymbolKind::Net: {
                // Round 38 US-38B: detect anonymous enums.
                // An enum declared without a typedef binds the
                // EnumType directly to the variable; lowRISC requires
                // every enum to be named via typedef so the type can
                // be referenced explicitly.
                auto& vs = member.as<slang::ast::ValueSymbol>();
                // Net declaration assignments drive continuously. A variable
                // initializer runs once and cannot establish a forwarding path.
                if (member.kind == slang::ast::SymbolKind::Net && vs.getInitializer()) {
                    slang::ast::NamedValueExpression target(vs, {vs.location, vs.location});
                    processContinuousAssign(target, *vs.getInitializer(), scopePath);
                }
                auto& t = vs.getType();
                if (t.kind == slang::ast::SymbolKind::EnumType &&
                    t.name.empty()) {
                    StyleObservation obs;
                    obs.kind = StyleObservation::Kind::AnonymousEnum;
                    obs.scopePath = scopePath;
                    obs.name = std::string(vs.name);
                    obs.location = vs.location;
                    populateLineColumn(obs);
                    obs.detail = fmt::format(
                        "anonymous enum bound to '{}' (lowRISC requires "
                        "`typedef enum {{...}} <name>_e;` first)",
                        std::string(vs.name));
                    graph_.styleObservations.push_back(std::move(obs));
                }
                // Round 38 US-38I: lowRISC requires `logic` (4-state)
                // for RTL signals; reject `bit`, `int`, `byte` etc.
                // 2-state scalar/integer types. Walk through packed-
                // array wrappers to reach the element scalar type.
                {
                    static const char* kBanned[] = {
                        "bit", "int", "shortint", "longint", "byte",
                        "integer", "real", "shortreal", "time"
                    };
                    auto check_type =
                        [&](const slang::ast::Type& ty) -> const char* {
                            const slang::ast::Type* p = &ty.getCanonicalType();
                            // Drill through array wrappers to the
                            // scalar element type.
                            for (int depth = 0; depth < 4; ++depth) {
                                if (p->kind == slang::ast::SymbolKind::PackedArrayType ||
                                    p->kind == slang::ast::SymbolKind::FixedSizeUnpackedArrayType) {
                                    p = &p->getArrayElementType()
                                            ->getCanonicalType();
                                    continue;
                                }
                                break;
                            }
                            for (const char* b : kBanned) {
                                if (p->name == b) return b;
                            }
                            return nullptr;
                        };
                    if (const char* banned = check_type(t)) {
                        StyleObservation obs;
                        obs.kind = StyleObservation::Kind::BannedStateType;
                        obs.scopePath = scopePath;
                        obs.name = std::string(vs.name);
                        obs.location = vs.location;
                        populateLineColumn(obs);
                        obs.detail = fmt::format(
                            "variable '{}' uses 2-state/non-logic type "
                            "'{}' (lowRISC requires `logic` for RTL)",
                            std::string(vs.name), banned);
                        graph_.styleObservations.push_back(std::move(obs));
                    }
                }
                break;
            }
            case slang::ast::SymbolKind::GenerateBlock: {
                auto& genBlock = member.as<slang::ast::GenerateBlockSymbol>();
                if (genBlock.isUninstantiated)
                    break;
                // Round 38 US-38C: lowRISC requires explicit
                // generate-block names. Slang auto-synthesizes
                // "genblk<N>" when the user omits the `: name`
                // label; flag those as a style observation.
                if (genBlock.name.empty() ||
                    (genBlock.name.starts_with("genblk") &&
                     std::all_of(genBlock.name.begin() +
                                     std::string_view("genblk").size(),
                                 genBlock.name.end(),
                                 [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))) {
                    StyleObservation obs;
                    obs.kind = StyleObservation::Kind::UnnamedGenerateBlock;
                    obs.scopePath = scopePath;
                    obs.name = std::string(genBlock.name);
                    obs.location = genBlock.location;
                    populateLineColumn(obs);
                    obs.detail = fmt::format(
                        "generate block at '{}' lacks an explicit `: name` "
                        "label (lowRISC requires lower_snake_case names)",
                        scopePath);
                    graph_.styleObservations.push_back(std::move(obs));
                }
                // Standalone generate blocks (if/case) — include name only if non-empty
                std::string blockScope = scopePath;
                if (!genBlock.name.empty())
                    blockScope = scopePath + "." + std::string(genBlock.name);
                visitScope(genBlock, blockScope);
                break;
            }
            case slang::ast::SymbolKind::GenerateBlockArray: {
                // Generate-for: each element is a GenerateBlock with an arrayIndex
                auto& genArray = member.as<slang::ast::GenerateBlockArraySymbol>();
                std::string arrayName(genArray.name);
                // Round 38 US-38C: generate-for array also needs an
                // explicit `: name` label. Slang synthesizes
                // "genblk<N>" when omitted.
                if (arrayName.empty() ||
                    (arrayName.starts_with("genblk") &&
                     std::all_of(arrayName.begin() +
                                     std::string_view("genblk").size(),
                                 arrayName.end(),
                                 [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))) {
                    StyleObservation obs;
                    obs.kind = StyleObservation::Kind::UnnamedGenerateBlock;
                    obs.scopePath = scopePath;
                    obs.name = arrayName;
                    obs.location = genArray.location;
                    populateLineColumn(obs);
                    obs.detail = fmt::format(
                        "generate-for array at '{}' lacks an explicit `: name` "
                        "label (lowRISC requires lower_snake_case names)",
                        scopePath);
                    graph_.styleObservations.push_back(std::move(obs));
                }
                for (auto& elem : genArray.members()) {
                    if (elem.kind == slang::ast::SymbolKind::GenerateBlock) {
                        auto& block = elem.as<slang::ast::GenerateBlockSymbol>();
                        if (block.isUninstantiated)
                            continue;
                        // Build indexed scope: parent.genblk[N]
                        std::string idxStr = block.arrayIndex
                            ? block.arrayIndex->toString()
                            : std::to_string(block.constructIndex);
                        std::string blockScope = scopePath + "." + arrayName + "[" + idxStr + "]";
                        visitScope(block, blockScope);
                    }
                }
                break;
            }
            default:
                break;
        }
    }
}

// Bind only complete, position-preserving expressions. On a dynamic or
// unsupported operand leave the original port-level fallback intact.
bool ConnectionExtractor::bindParts(const slang::ast::Expression& expr, const std::string& scopePath,
                                    const PortInfo& port, uint32_t offset, std::vector<RangeBinding>& bindings) {
    using namespace slang::ast;
    const auto& value = expr.unwrapImplicitConversions();
    if (const auto parts = packedParts(value); !parts.empty()) {
        const auto before = bindings.size();
        for (const auto* part : std::views::reverse(svlens::inDeclarationOrder(value, parts))) {
            if (!bindParts(*part, scopePath, port, offset, bindings)) {
                bindings.resize(before);
                return false;
            }
            offset += part->type->getBitWidth();
        }
        return true;
    }
    const bool driver = port.direction == ArgumentDirection::Out;
    const auto* ref = value.as_if<NamedValueExpression>();
    if (!driver &&
        (value.kind == ExpressionKind::IntegerLiteral || value.kind == ExpressionKind::UnbasedUnsizedIntegerLiteral ||
         (ref && ref->symbol.kind == SymbolKind::Parameter) || isConstantOnly(&value)))
        return true;
    if (const auto* repeat = value.as_if<ReplicationExpression>(); repeat && !driver) {
        // Elaboration fixes the total width. A zero repetition occupies no lanes.
        const auto total = value.type->getBitWidth();
        if (!total)
            return true;
        const auto width = repeat->concat().type->getBitWidth();
        if (!width || total % width || total > 4096 || total > port.width || offset > port.width - total)
            return false;
        const auto before = bindings.size();
        for (uint32_t bit = 0; bit < total; bit += width) {
            if (!bindParts(repeat->concat(), scopePath, port, offset + bit, bindings)) {
                bindings.resize(before);
                return false;
            }
        }
        return true;
    }
    auto add = [&](const WireRange& wire, int64_t shift, ConnectionKind kind) {
        const auto right = wire.right + (wire.left >= wire.right ? -shift : shift);
        bindings.push_back({port, driver, wire, port.fullPath(), right, kind, &value});
    };
    const bool inputBinding = &bindings == &rangeBindings_ && port.direction == ArgumentDirection::In;
    if (inputBinding && reductionInput(value)) {
        // Reuse the assignment model so a temporary wire does not change
        // support. These are possible influences, never exact driver copies.
        const auto deps = bitSupport(value);
        if (!deps)
            return false;
        const auto before = bindings.size();
        for (const auto& dep : *deps) {
            auto wire = sourceLane(dep, scopePath);
            if (!wire || dep.control) {
                bindings.resize(before);
                return false;
            }
            add(*wire, offset, ConnectionKind::Approximate);
        }
        return true;
    }
    if (inputBinding && value.kind == ExpressionKind::BinaryOp) {
        std::vector<Candidate> lanes;
        const auto* data = binaryRanges(value, scopePath, lanes);
        if (!data)
            return false;
        for (const auto& lane : lanes) {
            add(lane.wire, offset + lane.offset, ConnectionKind::Approximate);
            bindings.back().actual = data;
        }
        return true;
    }
    if (const auto* cast = value.as_if<ConversionExpression>(); inputBinding && cast && resizesNamedValue(*cast)) {
        const auto& signal = cast->operand();
        const auto input = signal.type->getBitWidth();
        const auto result = value.type->getBitWidth();
        auto wire = resolveWireRange(signal, scopePath, input);
        if (!wire)
            return false;
        const auto step = wire->left >= wire->right ? 1 : -1;
        wire->left = wire->right + step * int64_t(std::min(input, result) - 1);
        add(*wire, offset, ConnectionKind::Direct);
        // An unsigned extension adds no source. A signed extension
        // repeats the leftmost bit in either declaration direction.
        if (signal.type->isSigned() && result > input) {
            wire->right = wire->left;
            for (auto i = input; i < result; ++i)
                add(*wire, offset + i, ConnectionKind::Direct);
        }
        return true;
    }
    if (const auto* mux = value.as_if<ConditionalExpression>(); inputBinding && mux) {
        const uint32_t resultWidth = value.type->getBitWidth();
        const auto* known = mux->knownSide();
        if (!resultWidth || resultWidth > 4096 || offset >= port.width || mux->conditions.size() != 1)
            return false;
        const auto width = std::min(resultWidth, port.width - offset);
        const auto& select = *mux->conditions.front().expr;
        if (!known && (select.type->getBitWidth() != 1 || !resolveWireRange(select, scopePath, 1)))
            return false;

        // A branch is a possible source, never a mandatory driver or copy.
        const auto before = bindings.size();
        std::vector<bool> changed(width);
        std::optional<slang::SVInt> firstConstant;
        uint32_t dataWidth = 0;
        uint32_t shared = 0;
        // Defer coarse dependencies until every packed operand succeeds.
        auto dependency = [&](const Expression& source, uint32_t first, uint32_t count) {
            const auto key = fmt::format("{}::{}#mux{}", port.instancePath, port.portName, bindings.size());
            add({key, int64_t(count) - 1, 0}, offset + first, ConnectionKind::Approximate);
            bindings.back().selector = true;
            bindings.back().actual = &source;
        };
        auto reject = [&] {
            bindings.resize(before);
            return false;
        };
        for (const auto* arm : {&mux->left(), &mux->right()}) {
            if (known && arm != known)
                continue;
            const auto& raw = arm->unwrapImplicitConversions();
            const auto* constant = arm->getConstant();
            // Named constants may carry the value only on their symbol.
            if (const auto* ref = raw.as_if<NamedValueExpression>(); ref && !isConstantOnly(arm)) {
                if (ref->symbol.kind == SymbolKind::EnumValue)
                    constant = &ref->symbol.as<EnumValueSymbol>().getValue();
                else if (ref->symbol.kind == SymbolKind::Parameter)
                    constant = &ref->symbol.as<ParameterSymbol>().getValue();
            }
            std::optional<slang::SVInt> literal;
            if (constant && *constant && constant->isInteger())
                literal = constant->integer();
            else if (auto* integer = raw.as_if<IntegerLiteral>())
                literal = integer->getValue();
            else if (auto* unsized = raw.as_if<UnbasedUnsizedIntegerLiteral>())
                literal = unsized->getValue();
            if (literal) {
                if (literal->getBitWidth() != resultWidth)
                    return reject();
                // Compare states exactly. X and Z can carry control
                // dependence, but neither establishes a data driver.
                for (uint32_t bit = 0; bit < width; ++bit) {
                    const auto other = firstConstant ? (*firstConstant)[int32_t(bit)] : slang::logic_t{};
                    changed[bit] = !exactlyEqual((*literal)[int32_t(bit)], other);
                }
                firstConstant = std::move(literal);
                continue;
            }
            const auto cast = raw.kind == ExpressionKind::Call ? transformedOperand(raw) : std::nullopt;
            const auto& signal = cast ? cast->signal : raw;
            const uint32_t from = signal.type->getBitWidth();
            const bool positional = from && from <= resultWidth && signal.type->isIntegral() &&
                                    signal.type->isFourState() == arm->type->isFourState() &&
                                    arm->type->getBitWidth() == resultWidth && !hasNonIdentityConversion(signal);
            auto wire = positional ? resolveWireRange(signal, scopePath, from) : std::nullopt;
            if (!wire) {
                // Unsupported arithmetic and casts can still affect the
                // result. Preserve the other arm's independent lane map.
                dependency(*arm, 0, width);
                dataWidth = width;
                continue;
            }

            // Conditional operands share signedness. A signed operand paired
            // with an unsigned one is zero extended before the port conversion.
            const auto copied = std::min(from, width);
            const auto used = raw.type->isSigned() && value.type->isSigned() ? width : copied;
            const auto step = wire->left >= wire->right ? 1 : -1;
            wire->left = wire->right + step * int64_t(copied - 1);
            if (bindings.size() != before) {
                const auto& first = bindings[before].wire;
                // The same right-aligned source slice in both branches
                // contributes one data path and no selector dependence.
                if (wire->baseKey == first.baseKey && wire->right == first.right) {
                    shared = std::min(copied, bindings[before].width());
                    if (wire->left == first.left && used == dataWidth)
                        return true;
                }
            }
            if (copied > shared) {
                wire->right += step * int64_t(shared);
                add(*wire, offset + shared, ConnectionKind::Approximate);
            }
            wire->right = wire->left;
            for (uint32_t bit = copied; bit < used; ++bit)
                add(*wire, offset + bit, ConnectionKind::Approximate);
            dataWidth = std::max(used, dataWidth);
        }
        if (known)
            return true;
        // Above the data lanes, only unequal constant or padding bits
        // can depend on the selector.
        std::fill(changed.begin() + shared, changed.begin() + dataWidth, true);
        for (uint32_t bit = 0; bit < width;) {
            const auto first = bit;
            while (bit < width && changed[bit])
                ++bit;
            if (bit != first)
                dependency(select, first, bit - first);
            else
                ++bit;
        }
        return true;
    }
    if (inputBinding && value.kind == ExpressionKind::UnaryOp) {
        if (const auto operand = transformedOperand(value);
            operand && operand->signal.type->getBitWidth() == value.type->getBitWidth()) {
            const auto& signal = operand->signal;
            if (auto wire = resolveWireRange(signal, scopePath, signal.type->getBitWidth())) {
                add(*wire, offset, ConnectionKind::Approximate);
                bindings.back().actual = &signal;
                return true;
            }
        }
    }
    if (auto wire = resolveWireRange(value, scopePath, value.type->getBitWidth())) {
        add(*wire, offset, ConnectionKind::Direct);
        return true;
    }
    auto candidates = runtimeRanges(value, scopePath);
    for (const auto& piece : candidates)
        add(piece.wire, offset + piece.offset, ConnectionKind::Approximate);
    return !candidates.empty();
}

const slang::ast::Expression* ConnectionExtractor::portExpression(const slang::ast::InstanceSymbol& instance,
                                                                  const slang::ast::PortConnection& connection) {
    if (instance.arrayPath.empty())
        return connection.getExpression();
    // Keep one binding for dependency summaries, bit support and driver coverage.
    auto [entry, fresh] = arrayBindings_.try_emplace(&connection, nullptr);
    if (fresh) {
        const auto* expr = sv_cdccheck::connectionOf(instance, connection);
        entry->second = expr;
        if (expr) {
            // Array slicing creates literals after normal constant evaluation.
            // The selector readers rely on the AST's cached values.
            using namespace slang::ast;
            EvalContext context(instance, EvalFlags::CacheResults);
            auto cache = makeVisitor([&](auto&, const IntegerLiteral& literal) {
                if (!literal.getConstant())
                    literal.eval(context);
            });
            expr->visit(cache);
        }
    }
    return entry->second;
}

void ConnectionExtractor::processChildInstance(const slang::ast::InstanceSymbol& childInst,
                                                const std::string& scopePath) {
    // Slang puts the declared array indices on each leaf. Its local name can be empty.
    const auto name = sv_cdccheck::instanceName(childInst);
    const auto childPath = scopePath + "." + name;
    // Always kept (one per instance): instance-naming findings take their location from it.
    graph_.instances.push_back({scopePath, name, childInst.location});

    struct PortBridge {
        WireRange parent;
        WireRange internal;
        slang::ast::ArgumentDirection direction;
        uint32_t width;
        bool approximate;
    };
    std::vector<PortBridge> portBridges;
    const size_t linksBeforeChild = bitFlowLinks_.size();

    // Process port connections for the child instance
    auto portConns = childInst.getPortConnections();
    std::optional<OpenPortSyntax> openSyntax;
    for (size_t connectionIndex = 0; connectionIndex < portConns.size(); ++connectionIndex) {
        const auto* conn = portConns[connectionIndex];
        auto& portSym = conn->port;
        if (portSym.kind != slang::ast::SymbolKind::Port &&
            portSym.kind != slang::ast::SymbolKind::InterfacePort)
            continue;

        PortInfo pinfo;
        pinfo.instancePath = childPath;
        pinfo.portName = std::string(portSym.name);
        pinfo.location = portSym.location;

        if (portSym.kind == slang::ast::SymbolKind::Port) {
            auto& port = portSym.as<slang::ast::PortSymbol>();
            auto& portType = port.getType();
            pinfo.direction = port.direction;
            pinfo.width = portWidth(portType);
            pinfo.isSigned = portType.isSigned();
        } else {
            pinfo.direction = inferInterfaceDirection(*conn);
            pinfo.width = 0;
            pinfo.isSigned = false;
        }

        const auto* expr = portExpression(childInst, *conn);
        const slang::ast::Expression* binding = nullptr;
        if (expr && expr->kind != slang::ast::ExpressionKind::EmptyArgument) {
            binding = expr->kind == slang::ast::ExpressionKind::Assignment
                          ? &expr->as<slang::ast::AssignmentExpression>().left()
                          : &expr->unwrapImplicitConversions();
            pinfo.binding = binding->sourceRange.start();
        }
        // Always add the bundle-level port to allPorts
        const size_t portIndex = graph_.allPorts.size();
        graph_.allPorts.push_back(pinfo);

        // For interface ports with modports, also emit per-signal port entries
        if (portSym.kind == slang::ast::SymbolKind::InterfacePort) {
            const auto [ifaceSym, modport] = conn->getIfaceConn();
            if (modport) {
                // Get the interface instance name from the connection expression
                const slang::ast::Expression* ifaceExpr = conn->getExpression();
                std::string ifaceInstName;
                if (ifaceExpr) {
                    auto ifaceResolved = resolveExpr(ifaceExpr);
                    if (!ifaceResolved.netNames.empty())
                        ifaceInstName = ifaceResolved.netNames.front();
                }

                auto emitMember = [&](const slang::ast::ModportPortSymbol& modportPort, const std::string& portSuffix,
                                      bool scopedAlias) {
                    PortInfo signalPort;
                    signalPort.instancePath = childPath;
                    signalPort.portName = std::string(portSym.name) + portSuffix + "." + std::string(modportPort.name);
                    signalPort.direction = modportPort.direction;
                    signalPort.location = portSym.location;
                    signalPort.width = 0;
                    signalPort.isSigned = false;

                    // Try to get width from the internal symbol's type
                    if (modportPort.internalSymbol) {
                        auto& internalType = modportPort.internalSymbol->as<slang::ast::ValueSymbol>().getType();
                        signalPort.width = internalType.getBitWidth();
                        signalPort.isSigned = internalType.isSigned();
                    }

                    graph_.allPorts.push_back(signalPort);
                    graph_.connectedPorts.insert(signalPort.fullPath());

                    // Scalar ports retain their scope-relative may-flow key.
                    // Array elements use only the underlying symbol path:
                    // a port index need not match the connected array index.
                    if (scopedAlias && ifaceInstName.empty())
                        return;
                    auto emit = [&](const std::string& key, ConnectionKind kind) {
                        if (signalPort.direction == slang::ast::ArgumentDirection::InOut) {
                            netMap_[key].push_back({signalPort, true, kind});
                            netMap_[key].push_back({signalPort, false, kind});
                        } else {
                            const bool isDriver = signalPort.direction == slang::ast::ArgumentDirection::Out;
                            netMap_[key].push_back({signalPort, isDriver, kind});
                        }
                    };
                    if (scopedAlias)
                        emit(scopePath + "::" + ifaceInstName + "." +
                                 std::string(modportPort.name),
                             ConnectionKind::Approximate);
                    if (modportPort.internalSymbol) {
                        emit(modportPort.internalSymbol->getHierarchicalPath(), ConnectionKind::Direct);
                        const auto& memberType = modportPort.internalSymbol->as<slang::ast::ValueSymbol>().getType();
                        if (memberType.isIntegral() && memberType.hasFixedRange() &&
                            memberType.getFixedRange().fullWidth() == signalPort.width) {
                            const auto range = memberType.getFixedRange();
                            auto bindRange = [&](bool isDriver) {
                                rangeBindings_.push_back({signalPort, isDriver,
                                                          WireRange{modportPort.internalSymbol->getHierarchicalPath(),
                                                                    range.left, range.right},
                                                          signalPort.fullPath(), range.right, ConnectionKind::Direct});
                            };
                            if (signalPort.direction == slang::ast::ArgumentDirection::InOut) {
                                bindRange(true);
                                bindRange(false);
                            } else {
                                bindRange(signalPort.direction == slang::ast::ArgumentDirection::Out);
                            }
                        }
                    }
                };
                auto emitModport = [&](const slang::ast::ModportSymbol& selected, const std::string& suffix,
                                       bool scopedAlias) {
                    for (const auto& member : selected.members()) {
                        if (member.kind == slang::ast::SymbolKind::ModportPort)
                            emitMember(member.as<slang::ast::ModportPortSymbol>(), suffix, scopedAlias);
                    }
                };

                if (ifaceSym && ifaceSym->kind == slang::ast::SymbolKind::InstanceArray) {
                    const auto ranges = portSym.as<slang::ast::InterfacePortSymbol>().getDeclaredRange();
                    if (ranges && !ranges->empty()) {
                        auto visitArray = [&](auto&& self, const slang::ast::Symbol& symbol, size_t dimension,
                                              const std::string& suffix) -> void {
                            if (dimension == ranges->size()) {
                                if (symbol.kind == slang::ast::SymbolKind::Instance) {
                                    const auto& instance = symbol.as<slang::ast::InstanceSymbol>();
                                    const auto* selected = instance.body.find(modport->name);
                                    if (selected && selected->kind == slang::ast::SymbolKind::Modport)
                                        emitModport(selected->as<slang::ast::ModportSymbol>(), suffix, false);
                                }
                                return;
                            }
                            if (symbol.kind != slang::ast::SymbolKind::InstanceArray)
                                return;
                            const auto& array = symbol.as<slang::ast::InstanceArraySymbol>();
                            const auto range = (*ranges)[dimension];
                            if (array.elements.size() != static_cast<size_t>(range.fullWidth()))
                                return;
                            for (size_t ordinal = 0; ordinal < array.elements.size(); ++ordinal) {
                                // Slang's bound elements are in ascending formal-port index order,
                                // even when the connected array declares the opposite direction.
                                const auto index = static_cast<int64_t>(range.lower()) + static_cast<int64_t>(ordinal);
                                self(self, *array.elements[ordinal], dimension + 1,
                                     suffix + "[" + std::to_string(index) + "]");
                            }
                        };
                        visitArray(visitArray, *ifaceSym, 0, "");
                    }
                } else {
                    emitModport(*modport, "", true);
                }
            } else if (ifaceSym && ifaceSym->kind == slang::ast::SymbolKind::Instance) {
                const auto& iface = ifaceSym->as<slang::ast::InstanceSymbol>();
                const auto usage = scanInterfaceUsage(childInst, iface);
                for (const auto& member : iface.body.members()) {
                    const auto it = usage.find(&member);
                    if (it == usage.end() || (!it->second.read && !it->second.written))
                        continue;

                    PortInfo signalPort;
                    signalPort.instancePath = childPath;
                    signalPort.portName = std::string(portSym.name) + "." + std::string(member.name);
                    signalPort.location = member.location;
                    signalPort.direction = it->second.read && it->second.written ? slang::ast::ArgumentDirection::InOut
                                           : it->second.written                  ? slang::ast::ArgumentDirection::Out
                                                                                 : slang::ast::ArgumentDirection::In;
                    const auto& type = member.as<slang::ast::ValueSymbol>().getType();
                    signalPort.width = type.getBitWidth();
                    signalPort.isSigned = type.isSigned();
                    graph_.allPorts.push_back(signalPort);
                    graph_.connectedPorts.insert(signalPort.fullPath());

                    if (type.isIntegral() && type.hasFixedRange() &&
                        type.getFixedRange().fullWidth() == signalPort.width) {
                        const auto declared = type.getFixedRange();
                        auto bindRange = [&](bool isDriver, int64_t left, int64_t right, ConnectionKind kind) {
                            rangeBindings_.push_back({signalPort, isDriver,
                                                      WireRange{member.getHierarchicalPath(), left, right},
                                                      signalPort.fullPath(), declared.right, kind});
                        };
                        if (it->second.unknownWrite)
                            bindRange(true, declared.left, declared.right, ConnectionKind::Approximate);
                        if (it->second.unknownRead)
                            bindRange(false, declared.left, declared.right, ConnectionKind::Approximate);
                        for (const auto& [left, right] : it->second.writeRanges)
                            bindRange(true, left, right, ConnectionKind::Direct);
                        for (const auto& [left, right] : it->second.readRanges)
                            bindRange(false, left, right, ConnectionKind::Direct);
                        for (const auto& [left, right] : it->second.approximateWriteRanges)
                            bindRange(true, left, right, ConnectionKind::Approximate);
                        for (const auto& [left, right] : it->second.approximateReadRanges)
                            bindRange(false, left, right, ConnectionKind::Approximate);
                    } else {
                        auto& bindings = netMap_[member.getHierarchicalPath()];
                        if (it->second.written)
                            bindings.push_back({signalPort, true, ConnectionKind::Approximate});
                        if (it->second.read)
                            bindings.push_back({signalPort, false, ConnectionKind::Approximate});
                    }
                }
            }
        }

        if (!binding) {
            if (pinfo.direction == slang::ast::ArgumentDirection::Out ||
                pinfo.direction == slang::ast::ArgumentDirection::InOut) {
                if (!openSyntax)
                    openSyntax.emplace(childInst);
                if (auto site = openSyntax->site(portSym.name, connectionIndex, compilation_.getSourceManager()))
                    graph_.openPorts.emplace(pinfo.fullPath(), *site);
            }
            continue;
        }

        // Port has a non-empty expression — mark as connected
        graph_.connectedPorts.insert(pinfo.fullPath());

        auto resolved = resolveExpr(expr);
        if (resolved.tieOff)
            graph_.tieOffPorts.insert(pinfo.fullPath());
        if (resolved.tieOff && isConstantZero(expr))
            graph_.constantZeroTieOffPorts.insert(pinfo.fullPath());

        // A child may forward a floating or tri-state parent binding verbatim.
        if (portSym.kind == slang::ast::SymbolKind::Port && pinfo.direction == slang::ast::ArgumentDirection::In) {
            const auto* input = portSym.as<slang::ast::PortSymbol>().internalSymbol;
            if (input && definiteDrive(*expr))
                drivenInputs_.insert(input);
        }

        const bool packedInput = pinfo.direction == slang::ast::ArgumentDirection::In &&
                                 (binding->kind == slang::ast::ExpressionKind::Concatenation ||
                                  binding->kind == slang::ast::ExpressionKind::Replication);
        const bool canBridge = portSym.kind == slang::ast::SymbolKind::Port &&
                               (pinfo.direction == slang::ast::ArgumentDirection::In ||
                                pinfo.direction == slang::ast::ArgumentDirection::Out) &&
                               pinfo.width > 0 && pinfo.width <= 4096 && !hasNonIdentityConversion(*expr, packedInput);
        bool preciseSelectors = false;
        auto bridge = [&](const WireRange& parent, const slang::ast::Expression& actual, int64_t offset, uint32_t width,
                          bool approximate = false) {
            const auto& port = portSym.as<slang::ast::PortSymbol>();
            std::optional<WireRange> internal;
            if (const auto* internalExpr = port.getInternalExpr()) {
                if (!hasNonIdentityConversion(*internalExpr))
                    internal = resolveWireRange(*internalExpr, childPath, pinfo.width);
            } else if (port.isAnsiPort) {
                const auto& type = port.getType();
                if (type.isIntegral() && type.hasFixedRange() && type.getBitWidth() == pinfo.width) {
                    const auto range = type.getFixedRange();
                    const bool flatten = flatPackedArray(type);
                    internal = WireRange{childPath + "::" + std::string(portSym.name),
                                         flatten ? static_cast<int64_t>(pinfo.width) - 1 : range.left,
                                         flatten ? 0 : range.right};
                }
            }
            if (!internal)
                return;
            const auto step = internal->left >= internal->right ? 1 : -1;
            internal->right += step * offset;
            internal->left = internal->right + step * (int64_t(width) - 1);
            portBridges.push_back({parent, *internal, pinfo.direction, width, approximate});
            if (approximate && !preciseSelectors) {
                std::vector<std::string> refs;
                for (const auto* selector : runtimeSelectors(actual))
                    collectDependencyKeys(*selector, scopePath, refs);
                for (const auto& ref : refs)
                    selectorTargets_.emplace_back(ref, pinfo.direction == slang::ast::ArgumentDirection::In ? *internal
                                                                                                            : parent);
            }
            if (!approximate && pinfo.direction == slang::ast::ArgumentDirection::Out && port.internalSymbol &&
                (maxDepth_ < 0 || static_cast<int>(childInst.instanceDepth) <= maxDepth_)) {
                outputCopies_.push_back(
                    {*internal, parent, 0, 0, width, false, false, port.internalSymbol, namedBaseSymbol(actual)});
                outputCopies_.back().outputPort = portIndex;
            }
        };
        auto bridgeExtended = [&](WireRange wire, const slang::ast::Expression& signal, bool signExtend,
                                  bool transformed = false) {
            auto add = [&](uint32_t offset, uint32_t width) {
                // Plain extensions already have a direct range binding.
                if (transformed)
                    rangeBindings_.push_back({pinfo, false, wire, pinfo.fullPath(), wire.right - offset,
                                              ConnectionKind::Approximate, &signal});
                bridge(wire, signal, offset, width, true);
            };
            const uint32_t width = signal.type->getBitWidth();
            add(0, width);
            if (signExtend) {
                wire.right = wire.left;
                for (uint32_t bit = width; bit < pinfo.width; ++bit)
                    add(bit, 1);
            }
        };
        const auto& actual = *binding;
        if (canBridge && actual.type->isUnpackedArray()) {
            using namespace slang::ast;
            const auto& port = portSym.as<PortSymbol>();
            const auto* symbol = namedBaseSymbol(actual);
            if (symbol && port.isAnsiPort && port.internalSymbol && !port.getInternalExpr() &&
                port.getType().isEquivalent(*actual.type)) {
                const auto parent = arrayWords(actual, scopePath);
                const auto internal = arrayWords(port.getType(), childPath + "::" + pinfo.portName);
                if (!parent.empty() && parent.size() == internal.size()) {
                    const auto width = storageElement(*actual.type).getBitWidth();
                    const bool out = pinfo.direction == ArgumentDirection::Out;
                    // Whole-array control and mux dependencies still use
                    // the declaration key, even when all words are mapped.
                    if (actual.kind == ExpressionKind::NamedValue) {
                        const auto key = netKeyForExpression(actual, std::string(symbol->name), false, scopePath);
                        netMap_[key].push_back({pinfo, out, ConnectionKind::Direct, {}, 0, 0, true});
                    }
                    for (size_t i = 0; i < parent.size(); ++i) {
                        const auto& word = parent[i];
                        const int step = word.left >= word.right ? 1 : -1;
                        // Pin bits start at zero even for a slice high in the parent array.
                        const auto right = word.right - step * int64_t(i * width);
                        rangeBindings_.push_back({pinfo, out, word, pinfo.fullPath(), right, ConnectionKind::Direct,
                                                  out ? nullptr : &actual});
                        portBridges.push_back({word, internal[i], pinfo.direction, width, false});
                        if (out && (maxDepth_ < 0 || static_cast<int>(childInst.instanceDepth) <= maxDepth_)) {
                            outputCopies_.push_back(
                                {internal[i], word, 0, 0, width, false, false, port.internalSymbol, symbol});
                            outputCopies_.back().outputPort = portIndex;
                        }
                    }
                    continue;
                }
            }
        }
        if (recordPathBindings_ && canBridge && actual.type->isSimpleBitVector() &&
            actual.type->getBitWidth() == pinfo.width) {
            if (const auto* symbol = wholeSignal(actual))
                graph_.pathBindings.emplace(pinfo.fullPath(), symbol->getHierarchicalPath());
            else if (const auto* bit = actual.as_if<slang::ast::ElementSelectExpression>(); bit && pinfo.width == 1) {
                using namespace slang::ast;
                const auto lane = directSelectedRange(actual);
                if (lane && bit->value().kind == ExpressionKind::NamedValue && lane->member->kind == SymbolKind::Net) {
                    const auto& net = lane->member->as<NetSymbol>();
                    if (net.netType.netKind == NetType::Wire && !net.getFirstPortBackref() && !net.getInitializer() &&
                        !net.isConnectedToRefPort() && net.getType().isSimpleBitVector())
                        pathLanes_[&net].push_back(
                            {&bit->value(), pinfo.fullPath(), lane->right, pinfo.direction == ArgumentDirection::In});
                }
            }
        }
        if (recordUnreadOutputs_ && pinfo.direction == slang::ast::ArgumentDirection::Out &&
            actual.kind == slang::ast::ExpressionKind::NamedValue && actual.type->isIntegral()) {
            const auto& symbol = actual.as<slang::ast::NamedValueExpression>().symbol;
            using slang::ast::SymbolKind;
            const auto* scope = symbol.getParentScope();
            if (scope &&
                (scope->asSymbol().kind == SymbolKind::InstanceBody ||
                 scope->asSymbol().kind == SymbolKind::GenerateBlock) &&
                (symbol.kind == SymbolKind::Net || symbol.kind == SymbolKind::Variable) &&
                !symbol.getFirstPortBackref() && !symbol.isConnectedToRefPort() && !symbol.getInitializer())
                unreadCandidates_.emplace(&symbol, UnreadBinding{&actual, pinfo.fullPath()});
        }
        const auto selectors = runtimeSelectors(actual);
        // Controls still matter when a cast or the candidate bound prevents
        // projecting individual data lanes.
        if (!selectors.empty() && pinfo.direction == slang::ast::ArgumentDirection::In) {
            const std::string key = childPath + "::" + pinfo.portName + "#runtime_control";
            // Use one control binding per port, even if a dynamic read
            // produced many possible data bindings for the same destination.
            WireRange target{key, int64_t(pinfo.width) - 1, 0};
            if (canBridge && actual.type->getBitWidth() == pinfo.width) {
                using EK = slang::ast::ExpressionKind;
                const bool index =
                    selectors.size() == 1 && (actual.kind == EK::ElementSelect || actual.kind == EK::RangeSelect);
                size_t budget = 4096;
                const auto first = bitFlowLinks_.size();
                preciseSelectors =
                    recordSelectorLinks(index ? *selectors.front() : actual, target, scopePath, budget, index);
                if (preciseSelectors && bitFlowLinks_.size() != first) {
                    rangeBindings_.push_back({pinfo, false, target, pinfo.fullPath(), 0, ConnectionKind::Approximate});
                    bridge(target, actual, 0, pinfo.width, true);
                }
            }
            if (!preciseSelectors) {
                target.left = 0;
                rangeBindings_.push_back({pinfo, false, target, pinfo.fullPath(), 0, ConnectionKind::Approximate});
                std::vector<std::string> refs;
                for (const auto* selector : selectors)
                    collectDependencyKeys(*selector, scopePath, refs);
                for (const auto& ref : refs)
                    selectorTargets_.emplace_back(ref, target);
            }
        }
        // Validate each live mux arm in bindParts, including the promotion
        // of constants and the low ordinals that survive a narrow port.
        const auto* mux = actual.as_if<slang::ast::ConditionalExpression>();
        const bool inputChoice = mux && pinfo.direction == slang::ast::ArgumentDirection::In &&
                                 portSym.kind == slang::ast::SymbolKind::Port && pinfo.width <= 4096 &&
                                 expr->type->isFourState() == actual.type->isFourState();
        if (canBridge || inputChoice) {
            const auto begin = rangeBindings_.size();
            const bool repeated = actual.kind == slang::ast::ExpressionKind::Replication;
            const bool logicInput = (actual.kind == slang::ast::ExpressionKind::BinaryOp || isReduction(actual)) &&
                                    pinfo.direction == slang::ast::ArgumentDirection::In;
            const bool truncateMux = inputChoice && actual.type->getBitWidth() > pinfo.width;
            if ((repeated || logicInput || mux || !packedParts(actual).empty() || !selectors.empty()) &&
                (actual.type->getBitWidth() == pinfo.width || truncateMux) &&
                bindParts(actual, scopePath, pinfo, 0, rangeBindings_)) {
                if (checkPartialInputs_ && pinfo.direction == slang::ast::ArgumentDirection::In &&
                    hasKnownPadding(actual))
                    partialInputDrivers_.insert(pinfo.fullPath());
                for (size_t i = begin; i < rangeBindings_.size(); ++i) {
                    auto& part = rangeBindings_[i];
                    if (part.selector) {
                        using namespace slang::ast;
                        std::vector<std::string> refs;
                        collectDependencyKeys(*part.actual, scopePath, refs);
                        // Each selected bit in an expression can have its own driver.
                        auto addSelected = [&](const Expression& expr) {
                            const auto ref = resolveExpr(&expr);
                            for (const auto& name : ref.netNames)
                                refs.push_back(netKeyForExpression(expr, name, ref.is_absolute, scopePath));
                        };
                        auto selected =
                            makeVisitor([&](auto&, const ElementSelectExpression& expr) { addSelected(expr); },
                                        [&](auto&, const RangeSelectExpression& expr) { addSelected(expr); });
                        part.actual->visit(selected);
                        for (const auto& key : refs)
                            selectorTargets_.emplace_back(key, part.wire);
                    }
                    bridge(part.wire, *part.actual, std::abs(*part.portRight - part.wire.right), part.width(),
                           part.kind == ConnectionKind::Approximate);
                    if (part.selector)
                        part.actual = nullptr; // A dependency cannot establish input driver coverage.
                }
                // Only an aggregate unpacked port lacks individual bit
                // bindings. For all other drivers the candidate rows suffice.
                const auto* base = namedBaseSymbol(actual);
                if (!selectors.empty() && base && base->isValue() &&
                    base->as<slang::ast::ValueSymbol>().getType().isUnpackedArray())
                    netMap_[netKeyForExpression(actual, std::string(base->name), false, scopePath)].push_back(
                        {pinfo, pinfo.direction == slang::ast::ArgumentDirection::Out, ConnectionKind::Approximate});
                continue;
            }
        }

        if (resolved.netNames.empty()) {
            if (!resolved.tieOff && portSym.kind == slang::ast::SymbolKind::Port &&
                pinfo.direction == slang::ast::ArgumentDirection::In && pinfo.width && pinfo.width <= 4096 &&
                expr->type->getBitWidth() == pinfo.width) {
                if (auto transformed = transformedOperand(*expr)) {
                    const auto& signal = transformed->signal;
                    if (auto wire = resolveWireRange(signal, scopePath, signal.type->getBitWidth()))
                        bridgeExtended(*wire, signal, transformed->signExtend, true);
                }
            }
            continue;
        }

        const ConnectionKind kind = (portSym.kind == slang::ast::SymbolKind::InterfacePort ||
                                     resolved.approximate)
            ? ConnectionKind::Approximate
            : ConnectionKind::Direct;

        // Keep the width of the net a direct port connection names, so that a
        // net narrower than both ports it joins is not read as a full alias.
        std::optional<ConnectionWidths> widths;
        if (portSym.kind == slang::ast::SymbolKind::Port && kind == ConnectionKind::Direct &&
            resolved.netNames.size() == 1 && pinfo.width > 0)
            widths = connectionWidths(*expr, pinfo.width);

        // Even when the source lanes are approximate, a packed concatenation or cast
        // has a known width. Measure its result before the implicit port conversion.
        using EK = slang::ast::ExpressionKind;
        const bool direct = widths && (actual.kind == EK::NamedValue || actual.kind == EK::HierarchicalValue ||
                                       actual.kind == EK::RangeSelect || actual.kind == EK::ElementSelect);
        const bool sizedInput = pinfo.direction == slang::ast::ArgumentDirection::In &&
                                (actual.kind == EK::Concatenation || actual.kind == EK::Conversion);
        if (sizedInput && actual.kind == EK::Conversion && widths && !widths->name.empty() &&
            actual.type->getBitWidth() == pinfo.width && widths->net < pinfo.width && widths->narrowest == widths->net)
            graph_.explicitExtensions[pinfo.fullPath()] = {widths->net, widths->signExtend, widths->name};
        if ((direct || sizedInput) && !resolved.tieOff && selectors.empty() && pinfo.width &&
            (pinfo.direction == slang::ast::ArgumentDirection::In ||
             pinfo.direction == slang::ast::ArgumentDirection::Out) &&
            actual.type->isIntegral() && actual.type->getBitWidth() != pinfo.width) {
            auto& change = graph_.implicitWidthChanges[pinfo.fullPath()];
            change = {actual.type->getBitWidth(), actual.type->isSigned(), direct ? widths->name : ""};
            if (actual.kind == EK::Concatenation && change.width > pinfo.width) {
                // Only complete, known-zero operands at the MSB end prove padding.
                uint32_t zeros = 0;
                for (const auto* part : actual.as<slang::ast::ConcatenationExpression>().operands()) {
                    const auto* value = part->getConstant();
                    if (!value || !value->isInteger() || value->integer().hasUnknown() ||
                        value->integer().getActiveBits())
                        break;
                    zeros += part->type->getBitWidth();
                }
                change.dropsOnlyPadding = zeros >= change.width - pinfo.width;
            } else if (actual.kind == EK::Conversion && widths && !widths->name.empty() && change.width > pinfo.width &&
                       widths->net <= pinfo.width && widths->narrowest == widths->net) {
                // The named operand fits the input. Only cast-generated sign or zero bits are discarded.
                change.dropsOnlyPadding = true;
            }
        }

        for (const auto& netName : resolved.netNames) {
            std::string netKey = netKeyForExpression(*expr, netName, resolved.is_absolute, scopePath);

            // A wider parent net shares its low ordinals with the port.
            // Only a signed output can also drive data into the high bits.
            const bool widerActual = widths && widths->positional && widths->net > pinfo.width && widths->net <= 4096 &&
                                     widths->narrowest == pinfo.width &&
                                     (pinfo.direction == slang::ast::ArgumentDirection::In ||
                                      (pinfo.direction == slang::ast::ArgumentDirection::Out && direct));
            const bool smallerActual = widths && widths->positional && widths->net < pinfo.width &&
                                       widths->narrowest == widths->net &&
                                       pinfo.direction != slang::ast::ArgumentDirection::InOut;
            if (portSym.kind == slang::ast::SymbolKind::Port && kind == ConnectionKind::Direct &&
                resolved.netNames.size() == 1 && (!widths || widths->narrowest == pinfo.width || smallerActual)) {
                const auto wireWidth = smallerActual || widerActual ? widths->net : pinfo.width;
                if (auto wireRange = resolveWireRange(*expr, scopePath, wireWidth)) {
                    if (widerActual) {
                        const auto step = wireRange->left >= wireRange->right ? 1 : -1;
                        const int64_t msb = int64_t(pinfo.width) - 1;
                        wireRange->left = wireRange->right + step * msb;
                        if (pinfo.isSigned && pinfo.direction == slang::ast::ArgumentDirection::Out) {
                            auto high = *wireRange;
                            for (uint32_t i = pinfo.width; i < wireWidth; ++i) {
                                high.left = high.right = wireRange->right + step * int64_t(i);
                                rangeBindings_.push_back({pinfo, true, high, netKey, high.right - msb});
                                bridge(high, *expr, msb, 1);
                            }
                        }
                    }
                    if (pinfo.direction == slang::ast::ArgumentDirection::InOut) {
                        rangeBindings_.push_back({pinfo, true, *wireRange, netKey});
                        rangeBindings_.push_back({pinfo, false, *wireRange, netKey});
                    } else {
                        const bool isDriver = pinfo.direction == slang::ast::ArgumentDirection::Out;
                        rangeBindings_.push_back({pinfo, isDriver, *wireRange, netKey});
                        if (pinfo.direction == slang::ast::ArgumentDirection::In)
                            rangeBindings_.back().actual = &expr->unwrapImplicitConversions();
                    }
                    if ((canBridge && !smallerActual) || widerActual)
                        bridge(*wireRange, *expr, 0, pinfo.width);
                    else if (smallerActual && direct && pinfo.direction == slang::ast::ArgumentDirection::In &&
                             pinfo.width <= 4096 && actual.type->getBitWidth() == wireWidth)
                        bridgeExtended(*wireRange, actual, actual.type->isSigned());
                }
            }

            NetBinding binding{pinfo, false, kind};
            if (widths) {
                binding.net = widths->name.empty() ? hierarchicalNetName(netKey) : widths->name;
                binding.netWidth = widths->net;
                binding.narrowestWidth = widths->narrowest;
            }
            if (pinfo.direction == slang::ast::ArgumentDirection::InOut) {
                binding.isDriver = true;
                netMap_[netKey].push_back(binding); // driver
                binding.isDriver = false;
                netMap_[netKey].push_back(binding); // load
            } else {
                binding.isDriver = pinfo.direction == slang::ast::ArgumentDirection::Out;
                netMap_[netKey].push_back(std::move(binding));
            }
        }
    }

    const size_t rangesBeforeChild = rangeBindings_.size();

    // Recurse into child instance
    visitInstance(childInst, childPath);

    // Only bridge ports touched by an extracted internal bit-flow link. This
    // keeps unrelated large ports out of the bit graph while allowing a pure
    // `assign output_port = input_port` to connect its parent-side endpoints.
    if (!portBridges.empty()) {
        std::unordered_set<std::string> internalSources;
        std::unordered_set<std::string> internalDestinations;
        for (size_t i = linksBeforeChild; i < bitFlowLinks_.size(); ++i) {
            internalSources.insert(bitFlowLinks_[i].source.baseKey);
            internalDestinations.insert(bitFlowLinks_[i].dest.baseKey);
        }
        for (size_t i = rangesBeforeChild; i < rangeBindings_.size(); ++i) {
            if (rangeBindings_[i].isDriver)
                internalDestinations.insert(rangeBindings_[i].wire.baseKey);
            else
                internalSources.insert(rangeBindings_[i].wire.baseKey);
        }
        for (const auto& bridge : portBridges) {
            if (bridge.direction == slang::ast::ArgumentDirection::In &&
                internalSources.count(bridge.internal.baseKey)) {
                bitFlowLinks_.push_back(
                    {bridge.parent, bridge.internal, 0, 0, bridge.width, bridge.approximate, bridge.approximate});
            } else if (bridge.direction == slang::ast::ArgumentDirection::Out &&
                       internalDestinations.count(bridge.internal.baseKey)) {
                bitFlowLinks_.push_back({bridge.internal, bridge.parent, 0, 0, bridge.width, bridge.approximate, true});
            }
        }
    }

    if (recordPortDependencies_)
        summarizePortDependencies(childInst, childPath);
}

// Local wire reads may forward a tri-state driver through an alias. Only
// accept direct input data and known constants at this proof boundary.
bool ConnectionExtractor::definiteDrive(const slang::ast::Expression& value) const {
    using namespace slang::ast;
    bool definite = true;
    auto check = makeVisitor(
        [&](auto&, const IntegerLiteral& literal) { definite &= !literal.getValue().hasUnknown(); },
        [&](auto&, const UnbasedUnsizedIntegerLiteral& literal) { definite &= !literal.getValue().hasUnknown(); },
        [&](auto&, const NamedValueExpression& ref) {
            if (ref.symbol.kind == SymbolKind::Parameter) {
                const auto& v = ref.symbol.as<ParameterSymbol>().getValue();
                definite &= v.isInteger() && !v.integer().hasUnknown();
                return;
            }
            definite &= drivenInputs_.contains(&ref.symbol);
        },
        [&](auto& self, const ElementSelectExpression& select) {
            definite &= directSelectedRange(select).has_value();
            self.visitDefault(select);
        },
        [&](auto& self, const RangeSelectExpression& select) {
            definite &= directSelectedRange(select).has_value();
            self.visitDefault(select);
        },
        [&](auto& self, const BinaryExpression& op) {
            // A divide by zero produces X even with known operands.
            if (op.op == BinaryOperator::Divide || op.op == BinaryOperator::Mod) {
                const auto& rhs = op.right().unwrapImplicitConversions();
                const auto* value = rhs.getConstant();
                if (const auto* literal = rhs.as_if<IntegerLiteral>())
                    definite &= !literal->getValue().hasUnknown() && literal->getValue().getActiveBits() != 0;
                else
                    definite &= value && value->isInteger() && !value->integer().hasUnknown() &&
                                value->integer().getActiveBits() != 0;
            }
            self.visitDefault(op);
        },
        [&](auto&, const HierarchicalValueExpression&) { definite = false; },
        [&](auto&, const CallExpression&) { definite = false; });
    value.visit(check);
    return definite;
}

// A direct read or reduction consumes all selected lanes. A conversion,
// runtime selection or branch might instead discard some or all of them.
void ConnectionExtractor::recordLocalRead(const slang::ast::Expression& value) {
    using namespace slang::ast;
    const auto* read = &value.unwrapImplicitConversions();
    if (read->kind == ExpressionKind::UnaryOp) {
        const auto& op = read->as<UnaryExpression>();
        if (!isReduction(op))
            return;
        read = &op.operand().unwrapImplicitConversions();
    }
    const auto* symbol = namedBaseSymbol(*read);
    if (!symbol || symbol->kind != SymbolKind::Net || hasNonIdentityConversion(value))
        return;
    const auto& net = symbol->as<NetSymbol>();
    const auto& type = net.getType();
    if (net.netType.netKind != NetType::Wire || net.getFirstPortBackref() || net.getInitializer() ||
        net.isConnectedToRefPort() || !type.isSimpleBitVector() || type.getBitWidth() > 4096)
        return;
    if (read->kind == ExpressionKind::NamedValue)
        localReads_[symbol].push_back({0, type.getBitWidth() - 1});
    else if (const auto selected = directSelectedRange(*read)) {
        const auto right = type.getFixedRange().right;
        localReads_[symbol].push_back({std::abs(selected->right - right), std::abs(selected->left - right)});
    }
}

void ConnectionExtractor::processContinuousAssign(const slang::ast::Expression& target,
                                                  const slang::ast::Expression& value, const std::string& scopePath) {
    if (recordPathBindings_) {
        using namespace slang::ast;
        const auto& rhs = value.unwrapImplicitConversions();
        auto writes = makeVisitor([&](auto&, const ValueExpressionBase& ref) {
            const auto key = ref.symbol.getHierarchicalPath();
            auto [it, fresh] = graph_.pathAssignments.try_emplace(key);
            if (fresh && target.kind == ExpressionKind::NamedValue && rhs.kind == ExpressionKind::NamedValue &&
                target.type->isSimpleBitVector() && rhs.type->isSimpleBitVector() &&
                target.type->getBitWidth() == rhs.type->getBitWidth() && !hasNonIdentityConversion(value))
                it->second = rhs.as<NamedValueExpression>().symbol.getHierarchicalPath();
            else
                it->second.clear();
        });
        target.visit(writes);
    }
    if (recordLocalReads_)
        recordLocalRead(value);
    // Round 39 US-39B: any continuous assign means this module has
    // combinational logic context -- set flag before early returns.
    has_comb_context_ = true;
    // Synthesizability: a continuous assign is combinational; mark any
    // unpacked-array element-select read on its RHS (run before the
    // element-select early-return below).
    collectArrayCombReads(&value);
    if (const auto* net = namedBaseSymbol(target);
        net && (net->kind == slang::ast::SymbolKind::Net || net->kind == slang::ast::SymbolKind::Variable) &&
        definiteDrive(value)) {
        if (auto range = resolveWireRange(target, scopePath, target.type->getBitWidth()))
            recordDrive(net, *range, target.sourceRange.start());
    }
    const auto isModportMember = [](const slang::ast::Expression& expr) {
        if (expr.kind == slang::ast::ExpressionKind::MemberAccess)
            return expr.as<slang::ast::MemberAccessExpression>().member.kind == slang::ast::SymbolKind::ModportPort;
        if (expr.kind == slang::ast::ExpressionKind::HierarchicalValue)
            return expr.as<slang::ast::HierarchicalValueExpression>().symbol.kind ==
                   slang::ast::SymbolKind::ModportPort;
        return false;
    };
    // A known XOR mask can change values, but never moves a bit or
    // supplies a missing driver. Keep the data dependency approximate.
    if (value.kind == slang::ast::ExpressionKind::BinaryOp) {
        using namespace slang::ast;
        const auto& op = value.as<BinaryExpression>();
        if (op.op == BinaryOperator::BinaryXor) {
            for (const auto* mask : {&op.left(), &op.right()}) {
                const auto& data = mask == &op.left() ? op.right() : op.left();
                const auto& literal = mask->unwrapImplicitConversions();
                if (literal.kind != ExpressionKind::IntegerLiteral ||
                    literal.as<IntegerLiteral>().getValue().hasUnknown() || !namedBaseSymbol(data) ||
                    hasNonIdentityConversion(data) || !resolveWireRange(data, scopePath, data.type->getBitWidth()))
                    continue;
                const auto first = bitFlowLinks_.size();
                if (recordBitFlow(target, data, scopePath, true, true)) {
                    for (size_t i = first; i < bitFlowLinks_.size(); ++i)
                        bitFlowLinks_[i].positionalCoverage = true;
                    if (recordTrace_ && traceLinks_.contains(&data))
                        traceLinks_[&value] = traceLinks_.at(&data);
                    return;
                }
            }
        }
    }
    const bool directedModportCopy = isModportMember(target) && isModportMember(value);
    const bool hasConcat = target.kind == slang::ast::ExpressionKind::Concatenation ||
                           value.kind == slang::ast::ExpressionKind::Concatenation;
    const bool mappedBitFlow = recordBitFlow(target, value, scopePath, false, directedModportCopy);
    if (hasConcat)
        return;
    auto lhs = resolveExpr(&target);
    auto rhs = resolveExpr(&value);
    if (lhs.approximate || rhs.approximate ||
        lhs.netNames.size() != 1 || rhs.netNames.size() != 1)
        return;

    std::string lhsKey = netKeyForExpression(target, lhs.netNames.front(), lhs.is_absolute, scopePath);
    std::string rhsKey = netKeyForExpression(value, rhs.netNames.front(), rhs.is_absolute, scopePath);

    if (lhsKey == rhsKey)
        return;

    // Round 39 US-39B: collect _d-suffixed LHS names from continuous
    // assigns for the registered-output pairing check.  Round 39
    // review: shared with the always_comb path via collectDBaseFromLeaf.
    {
        const std::string& lhs_leaf = lhs.netNames.front();
        size_t br = lhs_leaf.find('[');
        std::string_view leaf =
            (br != std::string::npos) ? std::string_view(lhs_leaf).substr(0, br) : std::string_view(lhs_leaf);
        collectDBaseFromLeaf(leaf);
    }

    if (hasNonIdentityConversion(value)) {
        // Width- or state-changing casts are not whole-net aliases. Exact mapped bits
        // already have bit-flow links; unsupported forms keep only a coarse
        // may-dependency rather than inventing a direct full-width wire.
        if (!mappedBitFlow) {
            std::vector<std::string> refs;
            collectDependencyKeys(value, scopePath, refs);
            for (const auto& ref : refs) {
                if (ref != lhsKey)
                    proceduralDependencies_.emplace_back(ref, lhsKey);
            }
        }
        return;
    }
    if (directedModportCopy) {
        // A member-to-member assignment is directional. A whole-net alias
        // would also connect the output port back to the input port.
        if (!mappedBitFlow)
            proceduralDependencies_.emplace_back(rhsKey, lhsKey);
        return;
    }
    recordAlias(lhsKey, rhsKey);
}

void ConnectionExtractor::processProceduralBlock(const slang::ast::ProceduralBlockSymbol& block,
                                                 const std::string& scopePath) {
    if (block.procedureKind != slang::ast::ProceduralBlockKind::Always &&
        block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysComb &&
        block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF) {
        return;
    }

    // Synthesizability latch-inference scan. Classify this block as
    // clocked (always_ff, or a legacy `always` whose timing has an
    // edge), combinational (always_comb / always @(*) / always @(a or
    // b)), or neither. Clocked blocks contribute array-write facts;
    // combinational blocks contribute array-read facts. The verdict is
    // computed per array symbol at the end of visitInstance.
    bool combinational;
    {
        using slang::ast::ProceduralBlockKind;
        using slang::ast::TimingControlKind;
        bool isClocked = block.procedureKind == ProceduralBlockKind::AlwaysFF;
        bool isComb = block.procedureKind == ProceduralBlockKind::AlwaysComb;
        if (block.procedureKind == ProceduralBlockKind::Always) {
            // Inspect the wrapping timing control to tell a clocked
            // `always @(posedge clk)` from a combinational `always @(*)`.
            const slang::ast::Statement* body = &block.getBody();
            while (body && body->kind == slang::ast::StatementKind::Block)
                body = &body->as<slang::ast::BlockStatement>().body;
            if (body && body->kind == slang::ast::StatementKind::Timed) {
                const auto& tc = body->as<slang::ast::TimedStatement>().timing;
                auto hasEdge = [](const slang::ast::TimingControl& t) {
                    if (t.kind == TimingControlKind::SignalEvent)
                        return t.as<slang::ast::SignalEventControl>().edge != slang::ast::EdgeKind::None;
                    if (t.kind == TimingControlKind::EventList) {
                        for (const auto* e : t.as<slang::ast::EventListControl>().events) {
                            if (e && e->kind == TimingControlKind::SignalEvent &&
                                e->as<slang::ast::SignalEventControl>().edge != slang::ast::EdgeKind::None)
                                return true;
                        }
                    }
                    return false;
                };
                if (hasEdge(tc))
                    isClocked = true;
                else
                    isComb = true; // level-sensitive list / @(*) -> combinational
            }
        }
        if (isClocked) {
            // Inspect the D side only. A clocked assignment drives Q even
            // when some bits of the value being sampled have no driver.
            using namespace slang::ast;
            // A simple registered output is one continuous driver in its parent.
            // Never count branch writes or reset values as distinct drivers.
            if (block.getBody().kind == StatementKind::Timed) {
                const auto& body = block.getBody().as<TimedStatement>().stmt;
                if (const auto* copy = singleAssignment(body, true); copy && definiteDrive(copy->right())) {
                    const auto& lhs = copy->left();
                    if (auto range = resolveWireRange(lhs, scopePath, lhs.type->getBitWidth()))
                        recordDrive(namedBaseSymbol(lhs), *range, lhs.sourceRange.start());
                } else {
                    recordGuardedOutputs(body, /*nonblocking=*/true);
                }
            }
            auto captures =
                makeVisitor(visitActiveIf, visitActiveCase(block), [&](auto&, const AssignmentExpression& assign) {
                    const auto& target = assign.left();
                    const auto& value = assign.right().unwrapImplicitConversions();
                    const auto* reg = namedBaseSymbol(target);
                    if (assign.isLValueArg() || assign.isCompound() || !reg || hasNonIdentityConversion(value) ||
                        !reg->isValue() || !value.type->isIntegral() || !target.type->isIntegral())
                        return;
                    const auto& type = reg->as<ValueSymbol>().getType();
                    const auto width = value.type->getBitWidth();
                    if (!type.isIntegral() || !type.hasFixedRange() || type.getBitWidth() > 4096 ||
                        width != target.type->getBitWidth())
                        return;
                    auto dest = resolveWireRange(target, scopePath, width);
                    if (!dest)
                        return;
                    const auto range = type.getFixedRange();
                    const auto offset =
                        std::abs(dest->right - (range.fullWidth() == type.getBitWidth() ? range.right : 0));
                    if (offset + width > type.getBitWidth())
                        return;
                    const auto path = reg->getHierarchicalPath();
                    const auto dot = path.rfind('.');
                    if (dot == std::string::npos)
                        return;
                    PortInfo input{path.substr(0, dot), path.substr(dot + 1), ArgumentDirection::In,
                                   type.getBitWidth(),  type.isSigned(),      target.sourceRange.start()};
                    bindParts(value, scopePath, input, static_cast<uint32_t>(offset), captureInputs_);
                });
            block.getBody().visit(captures);
            std::unordered_set<const slang::ast::Symbol*> loopVars;
            scanClockedArrayWrites(block.getBody(), loopVars, /*inResetBranch=*/false);
        } else if (isComb) {
            if (block.procedureKind == ProceduralBlockKind::AlwaysComb)
                recordGuardedOutputs(block.getBody(), /*nonblocking=*/false);
            // Mark array element-select reads on assignment RHS sides
            // throughout the combinational body.
            collectArrayCombReadsInStatement(block.getBody());
        }
        combinational = isComb;
    }

    // Round 38 US-38A: lowRISC requires `always_ff` for sequential
    // and `always_comb` for combinational; the legacy `always @*` /
    // `always @(posedge clk)` form is discouraged because synthesis
    // cannot statically verify the intent. Record a style
    // observation so ConventionChecker can emit an INFO entry.
    if (block.procedureKind == slang::ast::ProceduralBlockKind::Always) {
        StyleObservation obs;
        obs.kind = StyleObservation::Kind::LegacyAlwaysBlock;
        obs.scopePath = scopePath;
        obs.location = block.location;
        populateLineColumn(obs);
        obs.detail = "legacy `always` block (use `always_ff` for "
                     "sequential or `always_comb` for combinational)";
        graph_.styleObservations.push_back(std::move(obs));
    }
    // Round 38 US-38F: lowRISC requires registered outputs (LHS of
    // non-blocking assignments inside always_ff) to end with `_q`
    // (single-stage) or `_q<digits>` (pipeline stages, e.g. `_q2`).
    // Walk the body's assignments only when this is an always_ff
    // block; comb / legacy always blocks have their own conventions.
    if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysFF) {
        std::function<void(const slang::ast::Statement&)> walk =
            [&](const slang::ast::Statement& s) {
                using SK = slang::ast::StatementKind;
                switch (s.kind) {
                    case SK::ExpressionStatement: {
                        auto& es = s.as<slang::ast::ExpressionStatement>();
                        if (es.expr.kind != slang::ast::ExpressionKind::Assignment)
                            return;
                        auto& a = es.expr.as<slang::ast::AssignmentExpression>();
                        if (!a.isNonBlocking())
                            return;
                        // Resolve LHS to a leaf name.
                        auto resolved = resolveExpr(&a.left());
                        if (resolved.netNames.empty())
                            return;
                        std::string lhs_name = resolved.netNames.front();
                        // Strip any [bit:select] / [range] for the
                        // suffix check.
                        size_t br = lhs_name.find('[');
                        std::string base = (br != std::string::npos)
                            ? lhs_name.substr(0, br)
                            : lhs_name;
                        // Round 38 architect feedback: skip
                        // hierarchical writes (`state_q.field`,
                        // `inst.signal`, modport member assignments).
                        // The `_q` rule is for internal registered
                        // local variables only; struct fields and
                        // submodule signals each have their own
                        // naming conventions and are NOT subject to
                        // the registered-output suffix.
                        if (base.find('.') != std::string::npos)
                            return;
                        std::string leaf = base;
                        // Anchor `_q` at end of leaf (R1 MAJOR): the
                        // previous rfind("_q") matched mid-string, so a
                        // comb signal like `data_qual_next` was flagged
                        // because `_q` inside `_qual` was found and the
                        // tail digit-check failed.  Now only accept the
                        // exact patterns `_q$` or `_q[0-9]+$`.
                        bool ok = false;
                        if (leaf.ends_with("_q")) {
                            ok = true;
                        } else if (leaf.size() >= 3) {
                            // Walk back from end while digits, then
                            // require the preceding two chars to be `_q`.
                            size_t i = leaf.size();
                            while (i > 0 && std::isdigit(static_cast<unsigned char>(leaf[i - 1])))
                                --i;
                            if (i < leaf.size() && i >= 2 && leaf[i - 2] == '_' && leaf[i - 1] == 'q') {
                                ok = true; // matches `_q[0-9]+$`
                            }
                        }
                        // Suppress noise for compiler-generated temps
                        // (slang prepends some such; treat empty leaf
                        // as already-bad and skip silently).
                        if (!ok && !leaf.empty()) {
                            StyleObservation obs;
                            obs.kind = StyleObservation::Kind::MissingQSuffix;
                            obs.scopePath = scopePath;
                            obs.name = leaf;
                            obs.location = a.left().sourceRange.start();
                            populateLineColumn(obs);
                            obs.detail = fmt::format(
                                "always_ff non-blocking LHS '{}' lacks `_q` "
                                "(or `_q<n>`) suffix (lowRISC registered-output "
                                "convention)",
                                leaf);
                            graph_.styleObservations.push_back(std::move(obs));
                        }
                        // Round 39 US-39B: collect base name of _q-suffixed
                        // registers for the d-suffix pairing check.
                        // Only collect when the name ends exactly with `_q`
                        // (single-stage); pipeline stages like `valid_q2`
                        // don't require a `valid_d` counterpart.
                        if (ok && leaf.size() >= 2 && leaf.ends_with("_q")) {
                            // Ends exactly with `_q` -- base is prefix.
                            registered_q_bases_.insert(leaf.substr(0, leaf.size() - 2));
                        }
                        return;
                    }
                    case SK::Block: {
                        auto& b = s.as<slang::ast::BlockStatement>();
                        walk(b.body);
                        return;
                    }
                    case SK::List: {
                        auto& l = s.as<slang::ast::StatementList>();
                        for (auto* c : l.list) if (c) walk(*c);
                        return;
                    }
                    case SK::Conditional: {
                        auto& c = s.as<slang::ast::ConditionalStatement>();
                        walk(c.ifTrue);
                        if (c.ifFalse) walk(*c.ifFalse);
                        return;
                    }
                    case SK::Timed: {
                        auto& t = s.as<slang::ast::TimedStatement>();
                        walk(t.stmt);
                        return;
                    }
                    case SK::Case: {
                        auto& cs = s.as<slang::ast::CaseStatement>();
                        for (const auto& g : cs.items)
                            if (g.stmt) walk(*g.stmt);
                        if (cs.defaultCase) walk(*cs.defaultCase);
                        return;
                    }
                    default:
                        return;
                }
            };
        walk(block.getBody());

        // Round 39 US-39A: lowRISC reset-polarity check.
        // Detect two violations for always_ff blocks:
        //   1. Comma-syntax sensitivity list: @(posedge clk, negedge rst)
        //      instead of the required @(posedge clk or negedge rst).
        //   2. Active-high reset: posedge on a signal whose name matches
        //      the active-high naming pattern (^rst_p or _rst_p).
        // Walk the syntax tree of the ProceduralBlockSyntax to inspect
        // the original source tokens (the AST loses the comma/or
        // distinction after elaboration).
        if (auto* blockSyn = block.getSyntax()) {
            using namespace slang::syntax;
            using slang::parsing::TokenKind;

            // The procedural-block syntax has a `statement` field which
            // for always_ff is a TimingControlStatement wrapping the @(...).
            auto& pbSyn = blockSyn->as<ProceduralBlockSyntax>();
            if (pbSyn.statement->kind == SyntaxKind::TimingControlStatement) {
                auto& tcStmt =
                    pbSyn.statement->as<TimingControlStatementSyntax>();
                auto& tcRef = *tcStmt.timingControl;

                if (tcRef.kind == SyntaxKind::EventControlWithExpression) {
                    auto& ecSyn =
                        tcRef.as<EventControlWithExpressionSyntax>();

                    // Walk the EventExpressionSyntax tree to:
                    //   a) detect any BinaryEventExpression whose separator
                    //      is a comma (instead of `or`)
                    //   b) collect all SignalEventExpressions so we can
                    //      check for active-high reset signals
                    bool hasCommaSeparator = false;

                    std::function<void(const EventExpressionSyntax&)> walkExpr =
                        [&](const EventExpressionSyntax& e) {
                            if (e.kind == SyntaxKind::ParenthesizedEventExpression) {
                                // @(posedge clk, negedge rst) wraps the
                                // event expression in parens at the syntax
                                // level. Unwrap and recurse into the inner
                                // event expression.
                                walkExpr(
                                    *e.as<ParenthesizedEventExpressionSyntax>()
                                        .expr);
                                return;
                            }
                            if (e.kind == SyntaxKind::BinaryEventExpression) {
                                auto& bin =
                                    e.as<BinaryEventExpressionSyntax>();
                                if (bin.operatorToken.kind == TokenKind::Comma)
                                    hasCommaSeparator = true;
                                walkExpr(*bin.left);
                                walkExpr(*bin.right);
                            } else if (e.kind ==
                                       SyntaxKind::SignalEventExpression) {
                                auto& sig =
                                    e.as<SignalEventExpressionSyntax>();
                                // Active-high reset: posedge on a signal
                                // whose name starts with `rst_p` or contains
                                // `_rst_p` (lowRISC active-high naming
                                // convention). Only flag PosEdge; negedge
                                // rst_n is the correct lowRISC form.
                                if (sig.edge.kind ==
                                    TokenKind::PosEdgeKeyword) {
                                    // Extract the signal name from the
                                    // expression text using the raw syntax
                                    // toString() for name matching.
                                    std::string sigText =
                                        sig.expr->toString();
                                    // Trim whitespace
                                    sigText.erase(
                                        sigText.begin(),
                                        std::find_if(sigText.begin(),
                                            sigText.end(),
                                            [](unsigned char c) {
                                                return !std::isspace(c);
                                            }));
                                    sigText.erase(
                                        std::find_if(sigText.rbegin(),
                                            sigText.rend(),
                                            [](unsigned char c) {
                                                return !std::isspace(c);
                                            }).base(),
                                        sigText.end());
                                    // Round 39 review: drive active-high
                                    // reset detection off the canonical
                                    // lowRISC active-low convention (signal
                                    // ends in `_n` / `_ni`) rather than a
                                    // hardcoded `rst_p` substring.  Any
                                    // posedge on a reset-named signal that
                                    // is NOT marked active-low is suspect.
                                    // This false-positive-fixes
                                    // `posedge rst_pulse` / `rst_pin` and
                                    // false-negative-fixes a bare `rst`.
                                    auto looks_like_reset = [](const std::string& s) {
                                        return s == "rst" || s.starts_with("rst_") || s.ends_with("_rst") ||
                                               s.find("_rst_") != std::string::npos || s == "reset" ||
                                               s.starts_with("reset_") || s.ends_with("_reset") ||
                                               s.find("_reset_") != std::string::npos;
                                    };
                                    auto is_active_low_named = [](const std::string& s) {
                                        return s.ends_with("_n") || s.ends_with("_ni");
                                    };
                                    // R1 MAJOR: strip trailing bracket
                                    // index (`rst_n[i]`, `rst_ni[0]`)
                                    // before suffix tests.  The previous
                                    // ends_with("_n") check failed on the
                                    // bracketed form, so a bracket-indexed
                                    // active-low reset was misclassified
                                    // as active-high.
                                    auto stripIndex = [](std::string s) {
                                        if (auto b = s.find('['); b != std::string::npos)
                                            s.resize(b);
                                        return s;
                                    };
                                    const auto bare = stripIndex(sigText);
                                    bool activeHigh = looks_like_reset(bare) && !is_active_low_named(bare);
                                    if (activeHigh) {
                                        StyleObservation obs;
                                        obs.kind = StyleObservation::Kind::
                                            ResetPolarityBad;
                                        obs.scopePath = scopePath;
                                        obs.name = sigText;
                                        obs.location = block.location;
                                        populateLineColumn(obs);
                                        obs.detail = fmt::format(
                                            "always_ff uses active-high reset "
                                            "'{}' (posedge) -- lowRISC "
                                            "requires active-low negedge "
                                            "rst_n*",
                                            sigText);
                                        graph_.styleObservations.push_back(
                                            std::move(obs));
                                    }
                                }
                            }
                        };

                    walkExpr(*ecSyn.expr);

                    if (hasCommaSeparator) {
                        StyleObservation obs;
                        obs.kind = StyleObservation::Kind::ResetPolarityBad;
                        obs.scopePath = scopePath;
                        obs.location = block.location;
                        populateLineColumn(obs);
                        obs.detail =
                            "always_ff sensitivity list uses comma syntax "
                            "`@(posedge clk, negedge rst)` -- lowRISC "
                            "requires `or` keyword: "
                            "`@(posedge clk or negedge rst)`";
                        graph_.styleObservations.push_back(std::move(obs));
                    }
                }
            }
        }
    }
    // Round 39 US-39B: collect _d-suffixed LHS names from always_comb
    // blocks for the registered-output pairing check. Walk blocking
    // assignments only (always_comb uses blocking); non-blocking in
    // comb context is already a separate style violation.
    if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysComb) {
        has_comb_context_ = true;
        std::function<void(const slang::ast::Statement&)> walk_comb =
            [&](const slang::ast::Statement& s) {
                using SK = slang::ast::StatementKind;
                switch (s.kind) {
                    case SK::ExpressionStatement: {
                        auto& es = s.as<slang::ast::ExpressionStatement>();
                        if (es.expr.kind != slang::ast::ExpressionKind::Assignment)
                            return;
                        auto& a = es.expr.as<slang::ast::AssignmentExpression>();
                        if (a.isNonBlocking())
                            return;
                        auto resolved = resolveExpr(&a.left());
                        if (resolved.netNames.empty())
                            return;
                        std::string lhs_name = resolved.netNames.front();
                        size_t br = lhs_name.find('[');
                        std::string_view leaf = (br != std::string::npos) ? std::string_view(lhs_name).substr(0, br)
                                                                          : std::string_view(lhs_name);
                        collectDBaseFromLeaf(leaf);
                        return;
                    }
                    case SK::Block: {
                        auto& b = s.as<slang::ast::BlockStatement>();
                        walk_comb(b.body);
                        return;
                    }
                    case SK::List: {
                        auto& l = s.as<slang::ast::StatementList>();
                        for (auto* c : l.list) if (c) walk_comb(*c);
                        return;
                    }
                    case SK::Conditional: {
                        auto& c = s.as<slang::ast::ConditionalStatement>();
                        walk_comb(c.ifTrue);
                        if (c.ifFalse) walk_comb(*c.ifFalse);
                        return;
                    }
                    case SK::Timed: {
                        auto& t = s.as<slang::ast::TimedStatement>();
                        walk_comb(t.stmt);
                        return;
                    }
                    case SK::Case: {
                        auto& cs = s.as<slang::ast::CaseStatement>();
                        for (const auto& g : cs.items)
                            if (g.stmt) walk_comb(*g.stmt);
                        if (cs.defaultCase) walk_comb(*cs.defaultCase);
                        return;
                    }
                    default:
                        return;
                }
            };
        walk_comb(block.getBody());

        scanIncompleteCombAssignments(block, scopePath);
    }

    if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysComb &&
        recordGuardedFlow(block.getBody(), scopePath))
        return;
    processProceduralStatement(block.getBody(), block, scopePath, combinational,
                               block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysComb &&
                                   singleAssignment(block.getBody()));
}

// Execute all writes together so a sibling assignment cannot erase a
// guard or leak its inputs into another output. Reject implicit holds.
bool ConnectionExtractor::recordGuardedFlow(const slang::ast::Statement& body, const std::string& scopePath) {
    using namespace slang::ast;
    BlockInputs block{body, {}, {}};
    struct Output {
        const NamedValueExpression* target;
        const Expression* initialCopy = nullptr;
        std::vector<bool> replaced;
        size_t writes = 0;
        size_t first = 0;
    };
    std::vector<Output> outputs;
    uint32_t width = 0;
    size_t writes = 0;
    bool guarded = false, computed = false;
    auto scan = [&](auto&& self, const Statement& stmt, unsigned depth) -> bool {
        if (depth > 32 || block.reads.size() > 512)
            return false;
        auto step = [&](const Statement& child) { return self(self, child, depth + 1); };
        switch (stmt.kind) {
        case StatementKind::Block:
            return step(stmt.as<BlockStatement>().body);
        case StatementKind::List:
            for (const auto* child : stmt.as<StatementList>().list)
                if (!child || !step(*child))
                    return false;
            return true;
        case StatementKind::VariableDeclaration: {
            // Slang places the induction variable declaration in a block
            // immediately before the for statement that also names it.
            const auto& local = stmt.as<VariableDeclStatement>().symbol;
            const auto* parent = local.getSyntax() ? local.getSyntax()->parent : nullptr;
            return parent && parent->kind == slang::syntax::SyntaxKind::ForVariableDeclaration &&
                   local.lifetime == VariableLifetime::Automatic;
        }
        case StatementKind::ForLoop: {
            const auto& loop = stmt.as<ForLoopStatement>();
            if (loop.loopVars.size() != 1 || !loop.initializers.empty() || !loop.stopExpr || loop.steps.size() != 1 ||
                !loop.loopVars.front()->getInitializer())
                return false;
            const auto* counter = loop.loopVars.front();
            const auto& update = *loop.steps.front();
            const auto* unary = update.as_if<UnaryExpression>();
            const auto* assign = update.as_if<AssignmentExpression>();
            if (!(unary && OpInfo::isLValue(unary->op) && unary->operand().getSymbolReference() == counter) &&
                !(assign && !assign->isNonBlocking() && !assign->timingControl &&
                  assign->left().getSymbolReference() == counter))
                return false;
            // BitModel bounds the iteration count and rejects a runtime stop.
            guarded = true;
            for (auto& out : outputs)
                out.initialCopy = nullptr;
            return step(loop.body);
        }
        case StatementKind::Conditional: {
            const auto& branch = stmt.as<ConditionalStatement>();
            if (branch.conditions.size() != 1 || branch.conditions.front().pattern)
                return false;
            guarded = true;
            block.reads.emplace_back(branch.conditions.front().expr, true);
            return step(branch.ifTrue) && (!branch.ifFalse || step(*branch.ifFalse));
        }
        case StatementKind::Case: {
            const auto& choice = stmt.as<CaseStatement>();
            if (choice.condition != CaseStatementCondition::Normal)
                return false;
            guarded = true;
            block.reads.emplace_back(&choice.expr, true);
            for (const auto& item : choice.items) {
                for (auto* e : item.expressions)
                    block.reads.emplace_back(e, true);
                if (!item.stmt || !step(*item.stmt))
                    return false;
            }
            return !choice.defaultCase || step(*choice.defaultCase);
        }
        case StatementKind::ExpressionStatement:
            break;
        default:
            return false;
        }

        const auto* assign = singleAssignment(stmt);
        if (!assign || ++writes > 128)
            return false;
        const auto& lhs = assign->left();
        const auto* base = &lhs;
        if (const auto* bit = lhs.as_if<ElementSelectExpression>()) {
            base = &bit->value();
            block.reads.emplace_back(&bit->selector(), true);
            guarded |= !isConstantOnly(&bit->selector());
        } else if (const auto* range = lhs.as_if<RangeSelectExpression>()) {
            base = &range->value();
            block.reads.emplace_back(&range->left(), true);
            block.reads.emplace_back(&range->right(), true);
            guarded |= !isConstantOnly(&range->left());
        }
        const auto* ref = base->as_if<NamedValueExpression>();
        if (!ref || ref->symbol.kind != SymbolKind::Variable || !ref->type->isSimpleBitVector() ||
            ref->symbol.isConnectedToRefPort())
            return false;
        auto it = std::ranges::find_if(outputs, [ref](const Output& o) { return &o.target->symbol == &ref->symbol; });
        if (it == outputs.end()) {
            if (ref->type->getBitWidth() > 1024 - width)
                return false;
            width += ref->type->getBitWidth();
            block.targets.push_back(ref);
            it = outputs.emplace(it, Output{ref, nullptr, {}});
            if (!guarded && base == &lhs) {
                it->initialCopy = &assign->right();
                it->replaced.resize(ref->type->getBitWidth());
            }
        } else if (it->initialCopy) {
            const auto field = directSelectedRange(lhs);
            if (!field)
                it->initialCopy = nullptr;
            else {
                const auto low = std::abs(field->right - ref->type->getFixedRange().right);
                const auto n = lhs.type->getBitWidth();
                if (size_t(low) + n > it->replaced.size())
                    return false;
                std::fill_n(it->replaced.begin() + low, n, true);
            }
        }
        ++it->writes;
        const auto kind = assign->right().unwrapImplicitConversions().kind;
        computed |= kind == ExpressionKind::UnaryOp || kind == ExpressionKind::BinaryOp ||
                    kind == ExpressionKind::ConditionalOp;
        block.reads.emplace_back(&assign->right(), false);
        return true;
    };
    if (!scan(scan, body, 0) || outputs.empty() || writes < 2)
        return false;
    if (!guarded && !computed) {
        // Leave independent copies on the positional path.
        bool readsTarget = false;
        auto visitor = makeVisitor([&](auto&, const NamedValueExpression& ref) {
            readsTarget |=
                std::ranges::any_of(outputs, [&](const Output& o) { return &ref.symbol == &o.target->symbol; });
        });
        for (const auto& [expr, control] : block.reads)
            expr->visit(visitor);
        if (!readsTarget)
            return false;
    }
    const auto deps = bitSupport(*outputs.front().target, &block);
    if (!deps)
        return false;
    // bitSupport emits dependencies in ascending output order. Commit
    // the trace spans only after all targets have been mapped.
    const auto first = bitFlowLinks_.size();
    uint32_t offset = 0;
    auto dep = deps->begin();
    for (auto& out : outputs) {
        out.first = bitFlowLinks_.size();
        const auto* target = out.target;
        const auto bits = target->type->getBitWidth();
        const auto dest = resolveWireRange(*target, scopePath, bits);
        if (!dest) {
            bitFlowLinks_.resize(first);
            return false;
        }
        for (; dep != deps->end() && dep->outputBit < offset + bits; ++dep) {
            const auto* symbol = namedBaseSymbol(*dep->source);
            const auto source = resolveWireRange(*dep->source, scopePath, dep->source->type->getBitWidth());
            if (!source || symbol == &target->symbol) {
                bitFlowLinks_.resize(first);
                return false;
            }
            const auto lane = dep->outputBit - offset;
            const bool copied = dep->source == out.initialCopy && !out.replaced[lane] && dep->inputBit == lane;
            bitFlowLinks_.push_back({*source, *dest, dep->inputBit, lane, 1, true, true, symbol, &target->symbol, false,
                                     copied, dep->control});
        }
        offset += bits;
    }
    if (recordTrace_) {
        size_t end = bitFlowLinks_.size();
        for (const auto& out : std::views::reverse(outputs)) {
            traceLinks_[out.target] = {out.first, end, out.writes - 1};
            end = out.first;
        }
        traceBlocks_[&body] = std::move(block.targets);
    }
    return true;
}

void ConnectionExtractor::scanIncompleteCombAssignments(const slang::ast::ProceduralBlockSymbol& block,
                                                        const std::string& scopePath) {
    using SK = slang::ast::StatementKind;
    // Secondary rule: in always_comb, a simple signal assigned only inside
    // an incomplete branch structure (an `if` with no `else`, or a `case`
    // with no `default`) and never given an unconditional default value
    // holds its previous value when no branch is taken -> the synthesizer
    // infers a latch. We track three sets and flag the conservative
    // intersection so the common default-then-override idiom (a signal
    // assigned unconditionally first, then overridden in a branch) stays
    // clean. WARN severity (non-fatal).
    std::unordered_set<std::string> assignedUnconditional;   // covered by a default
    std::unordered_set<std::string> assignedUnderIncomplete; // under if-no-else / case-no-default
    std::unordered_set<std::string> assignedInElseOrDefault; // in a covering branch
    std::unordered_map<std::string, slang::SourceLocation> firstIncompleteLoc;

    auto leafOf = [&](const slang::ast::Expression& lhs) -> std::string {
        auto resolved = resolveExpr(&lhs);
        if (resolved.netNames.empty())
            return {};
        std::string name = resolved.netNames.front();
        // Skip hierarchical / member writes and bit/element selects: only
        // whole simple-signal assignments participate in the latch rule.
        if (name.find('.') != std::string::npos || name.find('[') != std::string::npos)
            return {};
        return name;
    };

    // depth flags: underAnyConditional (inside any if/case), underIncomplete
    // (inside an if-without-else or case-without-default branch).
    std::function<void(const slang::ast::Statement&, bool, bool, bool)> walk =
        [&](const slang::ast::Statement& s, bool underAnyCond, bool underIncomplete, bool underElseOrDefault) {
            switch (s.kind) {
            case SK::ExpressionStatement: {
                auto& es = s.as<slang::ast::ExpressionStatement>();
                if (es.expr.kind != slang::ast::ExpressionKind::Assignment)
                    return;
                auto& a = es.expr.as<slang::ast::AssignmentExpression>();
                if (a.isNonBlocking())
                    return;
                std::string leaf = leafOf(a.left());
                if (leaf.empty())
                    return;
                if (!underAnyCond)
                    assignedUnconditional.insert(leaf);
                if (underIncomplete) {
                    assignedUnderIncomplete.insert(leaf);
                    firstIncompleteLoc.emplace(leaf, a.left().sourceRange.start());
                }
                if (underElseOrDefault)
                    assignedInElseOrDefault.insert(leaf);
                return;
            }
            case SK::Block:
                walk(s.as<slang::ast::BlockStatement>().body, underAnyCond, underIncomplete, underElseOrDefault);
                return;
            case SK::List:
                for (auto* c : s.as<slang::ast::StatementList>().list)
                    if (c)
                        walk(*c, underAnyCond, underIncomplete, underElseOrDefault);
                return;
            case SK::Timed:
                walk(s.as<slang::ast::TimedStatement>().stmt, underAnyCond, underIncomplete, underElseOrDefault);
                return;
            case SK::Conditional: {
                auto& c = s.as<slang::ast::ConditionalStatement>();
                bool hasElse = c.ifFalse != nullptr;
                // The if-true branch is "incomplete" when there is no
                // else; the else branch (if present) is a covering path.
                walk(c.ifTrue, true, underIncomplete || !hasElse, underElseOrDefault);
                if (c.ifFalse)
                    walk(*c.ifFalse, true, underIncomplete, /*underElseOrDefault=*/true);
                return;
            }
            case SK::Case: {
                auto& cs = s.as<slang::ast::CaseStatement>();
                bool hasDefault = cs.defaultCase != nullptr;
                for (const auto& g : cs.items)
                    if (g.stmt)
                        walk(*g.stmt, true, underIncomplete || !hasDefault, underElseOrDefault);
                if (cs.defaultCase)
                    walk(*cs.defaultCase, true, underIncomplete, /*underElseOrDefault=*/true);
                return;
            }
            default:
                return;
            }
        };
    walk(block.getBody(), false, false, false);

    for (const auto& leaf : assignedUnderIncomplete) {
        // Conservative: only flag when there is no unconditional default
        // and no assignment in any covering else/default branch. This
        // keeps default-then-override and fully-branched if/else clean.
        if (assignedUnconditional.count(leaf) || assignedInElseOrDefault.count(leaf))
            continue;
        SynthRisk risk;
        risk.kind = SynthRisk::Kind::IncompleteCombAssignment;
        risk.scopePath = scopePath;
        risk.signal = leaf;
        risk.isError = false; // WARN (non-fatal)
        auto it = firstIncompleteLoc.find(leaf);
        if (it != firstIncompleteLoc.end())
            risk.location = it->second;
        else
            risk.location = block.location;
        populateLineColumn(risk);
        risk.detail =
            fmt::format("signal '{}' is assigned in some but not all branches of an always_comb "
                        "if/case with no else/default and then read -> incomplete assignment may infer a latch.",
                        leaf);
        graph_.synthRisks.push_back(std::move(risk));
    }
}

void ConnectionExtractor::collectDependencyKeys(const slang::ast::Expression& expr, const std::string& scopePath,
                                                std::vector<std::string>& keys) {
    auto add = [&](const slang::ast::Expression& ref) {
        const auto resolved = resolveExpr(&ref);
        for (const auto& name : resolved.netNames) {
            const std::string key = netKeyForExpression(ref, name, resolved.is_absolute, scopePath);
            if (std::find(keys.begin(), keys.end(), key) == keys.end())
                keys.push_back(key);
        }
    };
    const auto selected = resolveExpr(&expr);
    if (std::any_of(selected.netNames.begin(), selected.netNames.end(),
                    [](const std::string& name) { return hasDynamicIndex(name); }))
        add(expr);
    auto visitor = slang::ast::makeVisitor(
        [&](auto&, const slang::ast::NamedValueExpression& ref) {
            if (ref.symbol.kind != slang::ast::SymbolKind::Parameter &&
                ref.symbol.kind != slang::ast::SymbolKind::TypeParameter &&
                ref.symbol.kind != slang::ast::SymbolKind::EnumValue)
                add(ref);
        },
        [&](auto&, const slang::ast::HierarchicalValueExpression& ref) { add(ref); },
        [&](auto&, const slang::ast::ArbitrarySymbolExpression& ref) { add(ref); },
        [&](auto&, const slang::ast::MemberAccessExpression& ref) { add(ref); });
    expr.visit(visitor);
}

// Resolve a bounded loop of bit or word copies as a unit. No partial results are
// kept if a bound, selector or step depends on runtime data.
void ConnectionExtractor::processCopyLoop(const slang::ast::Statement& stmt,
                                          const slang::ast::ProceduralBlockSymbol& owner,
                                          const std::string& scopePath) {
    using namespace slang::ast;
    const auto& loop = stmt.as<ForLoopStatement>();
    const auto* assign = singleAssignment(loop.body);
    if (!assign || loop.loopVars.size() != 1 || !loop.stopExpr || loop.steps.size() != 1 ||
        assign->left().kind != ExpressionKind::ElementSelect)
        return;
    const auto* var = loop.loopVars.front();
    const auto& dst = assign->left().as<ElementSelectExpression>();
    const auto width = dst.type->getBitWidth();
    const bool words = dst.value().type->isUnpackedArray();
    if (!var->getInitializer() || !width || !dst.type->isIntegral() || !namedBaseSymbol(dst))
        return;

    const auto* value = &assign->right().unwrapImplicitConversions();
    const Expression* other = nullptr;
    const Expression* control = nullptr;
    std::optional<WireRange> selector;
    if (const auto* mux = value->as_if<ConditionalExpression>()) {
        if (const auto* known = mux->knownSide()) {
            value = &known->unwrapImplicitConversions();
        } else {
            if (mux->conditions.size() != 1 || mux->conditions.front().pattern)
                return;
            control = &mux->conditions.front().expr->unwrapImplicitConversions();
            if (control->kind != ExpressionKind::NamedValue || control->type->getBitWidth() != 1 ||
                namedBaseSymbol(*control) == var || namedBaseSymbol(*control) == namedBaseSymbol(dst))
                return;
            selector = resolveWireRange(*control, scopePath, 1);
            if (!selector)
                return;
            value = &mux->left().unwrapImplicitConversions();
            other = &mux->right().unwrapImplicitConversions();
        }
    }
    const auto* src = value->as_if<ElementSelectExpression>();
    const auto* alt = other ? other->as_if<ElementSelectExpression>() : nullptr;
    if (!src || (other && !alt) || namedBaseSymbol(*src) == namedBaseSymbol(dst) ||
        (alt && namedBaseSymbol(*alt) == namedBaseSymbol(dst)))
        return;
    auto ranges = [&](const ElementSelectExpression& select) -> std::vector<WireRange> {
        const auto& base = select.value();
        if (select.type->getBitWidth() != width || select.type->isFourState() != dst.type->isFourState())
            return {};
        if (words) {
            if (base.kind != ExpressionKind::NamedValue || !base.type->isUnpackedArray() || !select.type->isIntegral())
                return {};
            const auto& symbol = base.as<NamedValueExpression>().symbol;
            return arrayWords(*base.type, netKeyForExpression(base, std::string(symbol.name), false, scopePath));
        }
        if (base.type->isSimpleBitVector())
            if (const auto wire = resolveWireRange(base, scopePath, base.type->getBitWidth()))
                return {*wire};
        return {};
    };
    auto from = ranges(*src);
    auto to = ranges(dst);
    auto second = alt ? ranges(*alt) : std::vector<WireRange>{};
    if (from.empty() || to.empty() || (alt && second.empty()))
        return;
    EvalContext context(owner);
    context.pushEmptyFrame();
    auto init = var->getInitializer()->eval(context);
    if (!init)
        return;
    context.createLocal(var, std::move(init));
    auto ordinal = [&](const ElementSelectExpression& select) -> std::optional<uint32_t> {
        const auto value = select.selector().eval(context);
        if (!value || !value.isInteger())
            return std::nullopt;
        const auto index = value.integer().as<int64_t>();
        const auto range = select.value().type->getFixedRange();
        if (!index || *index < range.lower() || *index > range.upper())
            return std::nullopt;
        return static_cast<uint32_t>(std::abs(*index - range.right));
    };
    // Later blocking assignments replace earlier writes to the same destination.
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> copies;
    for (size_t iteration = 0;; ++iteration) {
        const auto more = loop.stopExpr->eval(context);
        if (!more)
            return;
        if (!more.isTrue())
            break;
        const auto a = ordinal(*src);
        const auto b = ordinal(dst);
        const auto c = alt ? ordinal(*alt) : std::optional<uint32_t>(0);
        if (!a || !b || !c || iteration == 4096 || !loop.steps.front()->eval(context))
            return;
        copies[*b] = {*a, *c};
    }
    auto& writes = loopWrites_[&dst];
    const bool sameArray = alt && src->value().kind == ExpressionKind::NamedValue &&
                           alt->value().kind == ExpressionKind::NamedValue &&
                           namedBaseSymbol(*src) == namedBaseSymbol(*alt);
    for (const auto& [b, sources] : copies) {
        const auto& target = to[words ? b : 0];
        const bool selected = alt && !(sameArray && sources.first == sources.second);
        auto link = [&](const auto& ranges, const auto& source, uint32_t a) {
            bitFlowLinks_.push_back({ranges[words ? a : 0], target, words ? 0 : a, words ? 0 : b, width, selected, true,
                                     namedBaseSymbol(source), namedBaseSymbol(dst)});
        };
        link(from, *src, sources.first);
        if (selected) {
            link(second, *alt, sources.second);
            bitFlowLinks_.push_back({*selector, target, 0, words ? 0 : b, width, true, true, namedBaseSymbol(*control),
                                     namedBaseSymbol(dst)});
            bitFlowLinks_.back().control = true;
        }
        if (words)
            writes.push_back(target);
        else {
            const auto bit = target.right + (target.left >= target.right ? int64_t(b) : -int64_t(b));
            writes.push_back({target.baseKey, bit, bit, target.storageOffset});
        }
    }
}

void ConnectionExtractor::processProceduralStatement(const slang::ast::Statement& stmt,
                                                     const slang::ast::ProceduralBlockSymbol& owner,
                                                     const std::string& scopePath, bool combinational,
                                                     bool exactSingleAssignment, std::vector<std::string> guardKeys) {
    using SK = slang::ast::StatementKind;

    switch (stmt.kind) {
    case SK::ForLoop:
        if (combinational && guardKeys.empty())
            processCopyLoop(stmt, owner, scopePath);
        return;
    case SK::ExpressionStatement: {
        auto& exprStmt = stmt.as<slang::ast::ExpressionStatement>();
        auto& expr = exprStmt.expr;
        if (expr.kind != slang::ast::ExpressionKind::Assignment)
            return;

        auto& assign = expr.as<slang::ast::AssignmentExpression>();
        const auto firstLink = bitFlowLinks_.size();
        if (combinational) {
            const bool hasConcat = assign.left().kind == slang::ast::ExpressionKind::Concatenation ||
                                   assign.right().kind == slang::ast::ExpressionKind::Concatenation;
            const auto lhsWidth = assign.left().type ? assign.left().type->getBitWidth() : 0;
            const auto rhsWidth = assign.right().type ? assign.right().type->getBitWidth() : 0;
            const bool positionalCandidate =
                assign.isBlocking() && !assign.isCompound() && !assign.isLValueArg() && !assign.timingControl &&
                lhsWidth > 0 && lhsWidth == rhsWidth && !hasNonIdentityConversion(assign.left()) &&
                !hasNonIdentityConversion(assign.right()) && resolveWireRange(assign.left(), scopePath, lhsWidth) &&
                resolveWireRange(assign.right(), scopePath, rhsWidth);
            const bool directCandidate = exactSingleAssignment && positionalCandidate;
            bool mappedPositional = false;
            if (positionalCandidate)
                mappedPositional = recordBitFlow(assign.left(), assign.right(), scopePath, !directCandidate, true);
            else {
                const auto before = bitFlowLinks_.size();
                const auto kind = assign.right().unwrapImplicitConversions().kind;
                const bool standalone =
                    exactSingleAssignment && guardKeys.empty() &&
                    assign.left().kind == slang::ast::ExpressionKind::NamedValue &&
                    (kind == slang::ast::ExpressionKind::BinaryOp ||
                     kind == slang::ast::ExpressionKind::ConditionalOp || kind == slang::ast::ExpressionKind::UnaryOp ||
                     simplePackedCopy(assign.right()));
                if (recordBitFlow(assign.left(), assign.right(), scopePath, !standalone) && standalone)
                    return;
                if (guardKeys.empty() && bitFlowLinks_.size() > before &&
                    (!runtimeSelectors(assign.left()).empty() || !runtimeSelectors(assign.right()).empty()))
                    return;
            }
            if (mappedPositional && guardKeys.empty())
                bitFlowLinks_.back().positionalCoverage = true;
            if (mappedPositional && directCandidate)
                return;
            if (hasConcat) {
                std::vector<std::string> targets;
                collectDependencyKeys(assign.left(), scopePath, targets);
                for (const auto& guard : guardKeys) {
                    for (const auto& dest : targets) {
                        if (guard != dest)
                            proceduralDependencies_.emplace_back(guard, dest);
                    }
                }
                return;
            }
        }
        auto lhs = resolveExpr(&assign.left());
        if (combinational) {
            if (lhs.tieOff || lhs.netNames.size() != 1)
                return;
            const std::string dest =
                netKeyForExpression(assign.left(), lhs.netNames.front(), lhs.is_absolute, scopePath);
            // Keep the coarse dependency for transitive paths that the
            // bounded bit-flow graph cannot follow through later casts.
            const auto guards = guardKeys.size();
            collectDependencyKeys(assign.right(), scopePath, guardKeys);
            const auto target = resolveWireRange(assign.left(), scopePath, assign.left().type->getBitWidth());
            for (size_t i = 0; i < guardKeys.size(); ++i) {
                const auto& source = guardKeys[i];
                if (source == dest)
                    continue;
                proceduralDependencies_.emplace_back(source, dest);
                // An unmodeled condition or RHS can affect the written lanes.
                // Mapped data already has its own, more precise bit links.
                if (target && (i < guards || firstLink == bitFlowLinks_.size()))
                    selectorTargets_.emplace_back(source, *target, true);
            }
            return;
        }
        // A clocked assignment changes state; D and Q are not aliases in
        // the combinational connection graph, even approximately.
        return;
    }
        case SK::Timed: {
            auto& timed = stmt.as<slang::ast::TimedStatement>();
            processProceduralStatement(timed.stmt, owner, scopePath, combinational, exactSingleAssignment, guardKeys);
            return;
        }
        case SK::Block: {
            auto& block = stmt.as<slang::ast::BlockStatement>();
            // A conditional exit guards following writes in this named
            // block. Model the deciding bit separately from the data.
            if (combinational && block.blockSymbol && block.body.kind == SK::List) {
                using namespace slang::ast;
                std::vector<WireRange> exits;
                for (const auto* child : block.body.as<StatementList>().list) {
                    if (!child)
                        continue;
                    if (const auto* write = exits.empty() ? nullptr : singleAssignment(*child)) {
                        const auto& lhs = write->left();
                        const auto width = lhs.type->getBitWidth();
                        if (const auto out = width <= 4096 ? resolveWireRange(lhs, scopePath, width) : std::nullopt) {
                            for (const auto& bit : exits) {
                                BitFlowLink link{bit, *out, 0, 0, width, true, true};
                                link.control = true;
                                bitFlowLinks_.push_back(std::move(link));
                            }
                        }
                    }
                    processProceduralStatement(*child, owner, scopePath, true, exactSingleAssignment, guardKeys);
                    const auto* cond = child->as_if<ConditionalStatement>();
                    if (!cond || cond->conditions.size() != 1 || knownIfBranch(*cond))
                        continue;
                    auto exitsHere = [&](const Statement* branch) {
                        const auto* stop = branch ? branch->as_if<DisableStatement>() : nullptr;
                        return stop && stop->target.getSymbolReference() == block.blockSymbol;
                    };
                    if (exitsHere(&cond->ifTrue) == exitsHere(cond->ifFalse))
                        continue;
                    const auto& test = *cond->conditions.front().expr;
                    collectDependencyKeys(test, scopePath, guardKeys);
                    if (test.type->getBitWidth() == 1)
                        if (auto bit = resolveWireRange(test, scopePath, 1))
                            exits.push_back(std::move(*bit));
                }
                return;
            }
            processProceduralStatement(block.body, owner, scopePath, combinational, exactSingleAssignment, guardKeys);
            return;
        }
        case SK::List: {
            auto& list = stmt.as<slang::ast::StatementList>();
            for (auto* child : list.list) {
                if (child)
                    processProceduralStatement(*child, owner, scopePath, combinational, exactSingleAssignment,
                                               guardKeys);
            }
            return;
        }
        case SK::Conditional: {
            auto& cond = stmt.as<slang::ast::ConditionalStatement>();
            if (const auto known = knownIfBranch(cond)) {
                if (*known)
                    processProceduralStatement(cond.ifTrue, owner, scopePath, combinational, exactSingleAssignment,
                                               guardKeys);
                else if (cond.ifFalse)
                    processProceduralStatement(*cond.ifFalse, owner, scopePath, combinational, exactSingleAssignment,
                                               guardKeys);
                return;
            }
            if (combinational) {
                for (const auto& condition : cond.conditions)
                    collectDependencyKeys(*condition.expr, scopePath, guardKeys);
            }
            processProceduralStatement(cond.ifTrue, owner, scopePath, combinational, exactSingleAssignment, guardKeys);
            if (cond.ifFalse)
                processProceduralStatement(*cond.ifFalse, owner, scopePath, combinational, exactSingleAssignment,
                                           guardKeys);
            return;
        }
        case SK::Case: {
            auto& cs = stmt.as<slang::ast::CaseStatement>();
            // Round 38 US-38G: lowRISC requires `unique case` (or
            // `priority case`) and a mandatory `default:` branch.
            // Bare `case` without a check is flagged; missing default
            // is flagged separately.
            if (cs.check == slang::ast::UniquePriorityCheck::None) {
                StyleObservation obs;
                obs.kind = StyleObservation::Kind::MissingUniqueCase;
                obs.scopePath = scopePath;
                obs.location = cs.sourceRange.start();
                populateLineColumn(obs);
                obs.detail = "case statement lacks `unique`/`priority` "
                             "qualifier (lowRISC requires `unique case`)";
                graph_.styleObservations.push_back(std::move(obs));
            }
            if (!cs.defaultCase) {
                StyleObservation obs;
                obs.kind = StyleObservation::Kind::MissingCaseDefault;
                obs.scopePath = scopePath;
                obs.location = cs.sourceRange.start();
                populateLineColumn(obs);
                obs.detail = "case statement lacks `default:` branch "
                             "(lowRISC requires it for synthesis safety)";
                graph_.styleObservations.push_back(std::move(obs));
            }
            if (const auto known = knownCaseBranch(cs, owner)) {
                if (*known)
                    processProceduralStatement(**known, owner, scopePath, combinational, exactSingleAssignment,
                                               guardKeys);
                return;
            }
            // Recurse into each branch's body.
            if (combinational)
                collectDependencyKeys(cs.expr, scopePath, guardKeys);
            for (const auto& g : cs.items) {
                if (g.stmt) {
                    auto itemKeys = guardKeys;
                    if (combinational) {
                        for (const auto* itemExpr : g.expressions)
                            collectDependencyKeys(*itemExpr, scopePath, itemKeys);
                    }
                    processProceduralStatement(*g.stmt, owner, scopePath, combinational, exactSingleAssignment,
                                               itemKeys);
                }
            }
            if (cs.defaultCase)
                processProceduralStatement(*cs.defaultCase, owner, scopePath, combinational, exactSingleAssignment,
                                           guardKeys);
            return;
        }
        default:
            return;
    }
}

void ConnectionExtractor::recordAlias(const std::string& lhsKey, const std::string& rhsKey) {
    std::string lhsCanon = findCanonical(lhsKey);
    std::string rhsCanon = findCanonical(rhsKey);
    if (lhsCanon == rhsCanon)
        return;

    netAliases_[rhsCanon] = lhsCanon;
}

std::string ConnectionExtractor::findCanonical(const std::string& key) {
    std::string current = key;
    std::vector<std::string> path;
    size_t maxIter = netAliases_.size() + 1;
    size_t iter = 0;
    while (netAliases_.count(current) && iter++ < maxIter) {
        path.push_back(current);
        current = netAliases_.at(current);
    }
    // Path compression: point all visited nodes directly to root
    for (const auto& p : path)
        netAliases_[p] = current;
    return current;
}

bool ConnectionExtractor::RangeBinding::implicitExtension() const {
    return actual && !portRight && width() < port.width && actual->type->getBitWidth() == width();
}

// Driver ranges are ordinal, counted from the declared right bound.
void ConnectionExtractor::recordDrive(const slang::ast::Symbol* symbol, const WireRange& range,
                                      slang::SourceLocation location, const PortInfo* port) {
    using namespace slang::ast;
    if (!symbol)
        return;
    if (symbol->kind == SymbolKind::Variable) {
        const auto* port = symbol->as<ValueSymbol>().getFirstPortBackref();
        if (!port || port->port->direction != ArgumentDirection::Out)
            return;
    } else if (symbol->kind != SymbolKind::Net || symbol->as<NetSymbol>().netType.netKind != NetType::Wire)
        return;
    const auto& type = symbol->as<ValueSymbol>().getType();
    const auto& element = storageElement(type);
    if ((!element.isSimpleBitVector() && !element.isPackedArray() && !packedRecord(element)) ||
        !element.hasFixedRange() || type.getBitstreamWidth() > UINT32_MAX)
        return;
    const auto right = wireRight(element);
    const auto low = std::abs(range.right - right) + int64_t(range.storageOffset);
    const auto high = std::abs(range.left - right) + int64_t(range.storageOffset);
    if (low <= high && high < int64_t(type.getBitstreamWidth()))
        activeDrives_[symbol].push_back({{low, high}, location, port});
}

// An initialized wire can also have drivers on individual bits, through
// ports, primitives or aliases. Account for every use outside the driver.
const slang::ast::Expression* ConnectionExtractor::privateSource(const slang::ast::Expression& rhs,
                                                                 const Reads* reads) {
    using namespace slang::ast;
    const auto* ref = rhs.as_if<NamedValueExpression>();
    const auto* net = ref ? ref->symbol.as_if<NetSymbol>() : nullptr;
    if (!net || net->netType.netKind != NetType::Wire || net->getFirstPortBackref() || net->isConnectedToRefPort() ||
        !net->getType().isSimpleBitVector() || net->getDelay() || (!reads && !net->getInitializer()))
        return nullptr;
    const auto [drive0, drive1] = net->getDriveStrength();
    if (drive0 || drive1 || !allWireUses(rhs, reads))
        return nullptr;
    const auto* init = net->getInitializer();
    if (!init) {
        const auto it = wireAssignments_.find(net);
        if (it != wireAssignments_.end())
            init = it->second;
    }
    return init && !hasNonIdentityConversion(*init) ? init : nullptr;
}

bool ConnectionExtractor::allWireUses(const slang::ast::Expression& expr, const Reads* reads) {
    using namespace slang::ast;
    const auto* ref = expr.as_if<NamedValueExpression>();
    if (!ref)
        return false;
    if (!wireUses_) {
        auto& uses = wireUses_.emplace();
        bool unresolved = false;
        auto visitor = makeVisitor(
            [&](auto& self, const ContinuousAssignSymbol& symbol) {
                const auto* assign = symbol.getAssignment().as_if<AssignmentExpression>();
                const auto* lhs = assign ? assign->left().as_if<NamedValueExpression>() : nullptr;
                const auto* wire = lhs ? lhs->symbol.as_if<NetSymbol>() : nullptr;
                const auto [weak, strong] = symbol.getDriveStrength();
                // Exclude only the unique whole-wire driver from the use count.
                if (wire && !wire->getInitializer() && !wire->getFirstPortBackref() && !symbol.getDelay() && !weak &&
                    !strong && !assign->isCompound() && wireAssignments_.emplace(wire, &assign->right()).second)
                    assign->right().visit(self);
                else
                    self.visitDefault(symbol);
            },
            [&](auto&, const ValueExpressionBase& use) {
                if (use.symbol.kind == SymbolKind::Net || use.symbol.getFirstPortBackref())
                    uses[&use.symbol].push_back(&use);
            },
            [&](auto&, const UninstantiatedDefSymbol&) { unresolved = true; });
        compilation_.getRoot().visit(visitor);
        // Wildcard connections on unresolved instances may hide a writer.
        if (unresolved)
            uses.clear();
    }
    const auto it = wireUses_->find(&ref->symbol);
    if (it == wireUses_->end())
        return false;
    const auto& uses = it->second;
    if (!reads)
        return uses.size() == 1 && uses.front() == ref;
    // A default assignment pattern can repeat a single AST node in many
    // lanes. Count equality alone could hide a writer or depend on source order.
    return uses.size() <= reads->size() &&
           std::ranges::all_of(uses, [&](const auto* use) { return reads->contains(use); });
}

// Intersect writes across branches. For driver checks a default assignment
// survives optional overrides only when every possible write is known.
// Input grading keeps the stricter one-write-per-path requirement.
ConnectionExtractor::Writes ConnectionExtractor::guaranteedWrites(const slang::ast::Statement& stmt, bool nonblocking,
                                                                  bool* allKnown) {
    using namespace slang::ast;
    if (stmt.kind == StatementKind::Block) {
        const auto& block = stmt.as<BlockStatement>();
        if (allKnown && block.blockKind != StatementBlockKind::Sequential) {
            *allKnown = false;
            return {};
        }
        return guaranteedWrites(block.body, nonblocking, allKnown);
    }
    if (stmt.kind == StatementKind::Conditional) {
        const auto& branch = stmt.as<ConditionalStatement>();
        if (!branch.ifFalse && !allKnown)
            return {};
        auto yes = guaranteedWrites(branch.ifTrue, nonblocking, allKnown);
        if (!branch.ifFalse)
            return {};
        const auto no = guaranteedWrites(*branch.ifFalse, nonblocking, allKnown);
        std::erase_if(yes, [&](const auto* symbol) { return !no.contains(symbol); });
        return yes;
    }
    // A case without a default cannot establish a driver by itself.
    // Still inspect every arm for a high-impedance override.
    if (allKnown && stmt.kind == StatementKind::Case) {
        const auto& branch = stmt.as<CaseStatement>();
        if (branch.condition != CaseStatementCondition::Normal) {
            *allKnown = false;
            return {};
        }
        auto common = branch.defaultCase ? guaranteedWrites(*branch.defaultCase, nonblocking, allKnown) : Writes{};
        for (const auto& item : branch.items) {
            const auto targets = guaranteedWrites(*item.stmt, nonblocking, allKnown);
            std::erase_if(common, [&](const auto* symbol) { return !targets.contains(symbol); });
        }
        return common;
    }
    Writes result;
    auto add = [&](const Statement& leaf) {
        const auto* copy = singleAssignment(leaf, nonblocking);
        if (!copy)
            return false;
        const auto& rhs = copy->right();
        if (!definiteDrive(rhs)) {
            const auto* init = allKnown ? privateSource(rhs) : nullptr;
            if (!init || !definiteDrive(*init))
                return false;
        }
        const auto& lhs = copy->left();
        if (lhs.kind == ExpressionKind::NamedValue)
            return result.insert(namedBaseSymbol(lhs)).second;
        const auto* signal = allKnown ? wholeSignal(lhs) : nullptr;
        return signal && result.insert(signal).second;
    };
    if (stmt.kind == StatementKind::List) {
        for (const auto* child : stmt.as<StatementList>().list) {
            if (!child) {
                if (allKnown)
                    *allKnown = false;
                return {};
            }
            if (allKnown)
                result.merge(guaranteedWrites(*child, nonblocking, allKnown));
            else if (!add(*child))
                return {};
        }
    } else if (!add(stmt)) {
        if (allKnown)
            *allKnown = false;
        return {};
    }
    return result;
}

void ConnectionExtractor::recordGuardedOutputs(const slang::ast::Statement& body, bool nonblocking) {
    using namespace slang::ast;
    bool allKnown = true;
    auto outputs = guaranteedWrites(body, nonblocking, &allKnown);
    if (!allKnown)
        return;
    for (const auto* symbol : outputs) {
        if (symbol->kind != SymbolKind::Variable)
            continue;
        const auto& variable = symbol->as<ValueSymbol>();
        const auto* port = variable.getFirstPortBackref();
        if (port && port->port->direction == ArgumentDirection::Out && variable.getType().isSimpleBitVector())
            guardedOutputs_.insert(symbol);
    }
}

void ConnectionExtractor::projectOutputDrives() {
    using namespace slang::ast;
    // Visit a child's drivers before projecting them onto its parent.
    // The same port still counts as one driver if its internal writes overlap.
    for (const auto& link : std::views::reverse(outputCopies_)) {
        auto it = activeDrives_.find(link.sourceSymbol);
        if (it == activeDrives_.end())
            continue;
        const auto& element = storageElement(link.sourceSymbol->as<ValueSymbol>().getType());
        const auto offset = std::abs(link.source.right - wireRight(element)) + int64_t(link.source.storageOffset);
        std::vector<BitRange> driven(it->second.begin(), it->second.end());
        mergeBitRanges(driven);
        for (const auto& bits : driven) {
            const auto low = std::max<int64_t>(0, bits.low - offset);
            const auto high = std::min<int64_t>(link.width - 1, bits.high - offset);
            if (low > high)
                continue;
            auto projected = link.dest;
            const int step = projected.left >= projected.right ? 1 : -1;
            projected.left = link.dest.right + step * high;
            projected.right = link.dest.right + step * low;
            const auto& port = graph_.allPorts[link.outputPort];
            recordDrive(link.destSymbol, projected, port.binding, &port);
        }
    }
}

void ConnectionExtractor::findDriverConflicts() {
    using namespace slang::ast;
    // The opt-in partial-input grade must not inherit new conflict evidence.
    auto previous = checkPartialInputs_ && !guardedOutputs_.empty() ? std::optional{activeDrives_} : std::nullopt;
    for (const auto* output : guardedOutputs_) {
        const auto width = output->as<ValueSymbol>().getType().getBitWidth();
        activeDrives_[output].push_back({{0, width - 1}});
    }
    projectOutputDrives();
    for (auto& [symbol, ranges] : activeDrives_) {
        if (symbol->kind != SymbolKind::Net || ranges.size() < 2)
            continue;
        std::ranges::sort(ranges, {}, &BitRange::low);
        int64_t end = -1;
        std::vector<BitRange> overlap;
        for (const auto& range : ranges) {
            if (range.low <= end)
                overlap.push_back({range.low, std::min(end, range.high)});
            end = std::max(end, range.high);
        }
        if (overlap.empty())
            continue;
        mergeBitRanges(overlap);
        const auto path = symbol->getHierarchicalPath();
        const auto& net = symbol->as<NetSymbol>();
        PortInfo port{path.substr(0, path.rfind('.')), std::string(net.name),
                      ArgumentDirection::Out,          uint32_t(net.getType().getBitstreamWidth()),
                      net.getType().isSigned(),        net.location};
        ConnectionGraph::DriverConflict conflict{port, std::move(overlap), {}};
        for (const auto& range : ranges) {
            if (!range.location.valid())
                continue;
            auto hit = std::ranges::lower_bound(conflict.overlap, range.low, {}, &BitRange::high);
            if (hit != conflict.overlap.end() && hit->low <= range.high)
                conflict.sites.push_back({range, range.location, range.port ? range.port->fullPath() : ""});
        }
        graph_.driverConflicts.emplace(path, std::move(conflict));
    }
    if (previous) {
        activeDrives_ = std::move(*previous);
        projectOutputDrives();
    }
}

// Port edges omit constants, local registers and most procedural writes.
// Check the declaration itself before calling an input bit undriven.
void ConnectionExtractor::findUndrivenBits(const slang::ast::InstanceSymbol& top) {
    using namespace slang::ast;
    struct Origin {
        const Symbol* wire = nullptr;
        uint32_t ordinal = 0;
    };
    struct Coverage {
        int64_t right;
        std::vector<Origin> origins;
        std::vector<bool> proven;     // positive evidence, separate from possible writers
        std::vector<uint8_t> writers; // zero, one, or multiple possible writers
        std::vector<const BitFlowLink*> copies;
        bool queued = false;

        size_t start(const WireRange& range) const {
            return range.storageOffset + static_cast<size_t>(std::abs(range.right - right));
        }
    };
    std::unordered_map<const Symbol*, Coverage> driven;
    auto track = [&](const Symbol* symbol) -> Coverage* {
        if (!symbol || (symbol->kind != SymbolKind::Variable && symbol->kind != SymbolKind::Net))
            return nullptr;
        if (auto it = driven.find(symbol); it != driven.end())
            return &it->second;
        const auto& value = symbol->as<ValueSymbol>();
        const auto& type = value.getType();
        const auto* element = &storageElement(type);
        if ((!element->isSimpleBitVector() && !element->isPackedArray() &&
             element->getCanonicalType().kind != SymbolKind::PackedStructType) ||
            type.getBitstreamWidth() > 4096 || (symbol->kind != SymbolKind::Net && value.getInitializer()) ||
            value.isConnectedToRefPort())
            return nullptr;
        if (symbol->kind == SymbolKind::Net) {
            const auto kind = symbol->as<NetSymbol>().netType.netKind;
            if (kind != NetType::Wire && kind != NetType::Tri && kind != NetType::UWire)
                return nullptr;
        }
        for (auto* ref = value.getFirstPortBackref(); ref; ref = ref->getNextBackreference()) {
            if (ref->port->direction != ArgumentDirection::Out)
                return nullptr;
        }
        auto& coverage = driven[symbol];
        coverage.right = wireRight(*element);
        coverage.writers.resize(type.getBitstreamWidth(), value.getInitializer() ? 1 : 0);
        return &coverage;
    };
    for (const auto& load : rangeBindings_) {
        if (!load.isDriver && load.actual)
            track(namedBaseSymbol(*load.actual));
    }
    for (const auto& load : captureInputs_)
        track(namedBaseSymbol(*load.actual));
    for (const auto& [wire, reads] : localReads_)
        track(wire);
    if (driven.empty())
        return;

    // An input port is an external source inside its module. For an
    // output, the parent sees only the bits actually driven in the child.
    for (const auto* links : {&bitFlowLinks_, &outputCopies_}) {
        for (const auto& link : *links) {
            if ((!link.approximate || link.positionalCoverage || link.runtimeRead) && track(link.destSymbol)) {
                if (auto* source = track(link.sourceSymbol))
                    source->copies.push_back(&link);
            }
        }
    }

    auto write = [&](auto&& self, const Expression& lhs) -> void {
        if (lhs.kind == ExpressionKind::Concatenation) {
            for (const auto* part : lhs.as<ConcatenationExpression>().operands())
                self(self, *part);
            return;
        }
        if (lhs.kind == ExpressionKind::Streaming) {
            for (const auto& stream : lhs.as<StreamingConcatenationExpression>().streams())
                self(self, *stream.operand);
            return;
        }
        const auto* symbol = namedBaseSymbol(lhs);
        auto it = driven.find(symbol ? symbol : lhs.getSymbolReference());
        if (it == driven.end())
            return;
        auto& coverage = it->second;
        auto& writers = coverage.writers;
        if (auto loop = loopWrites_.find(&lhs); loop != loopWrites_.end()) {
            for (const auto& piece : loop->second) {
                const auto pos = coverage.start(piece);
                const auto end = pos + std::abs(piece.left - piece.right) + 1;
                for (auto bit = pos; bit < end && bit < writers.size(); ++bit)
                    if (writers[bit] < 2)
                        ++writers[bit];
            }
            return;
        }
        size_t start = 0;
        const auto width = portWidth(*lhs.type);
        if (!width || width > writers.size()) {
            std::fill(writers.begin(), writers.end(), 2);
            return;
        }
        if (lhs.kind != ExpressionKind::NamedValue) {
            const auto range = resolveWireRange(lhs, {}, width);
            if (!range || coverage.start(*range) + width > writers.size()) {
                // An indexed write cannot cover unrelated fields or elements.
                const auto pieces = runtimeRanges(lhs, {});
                if (pieces.empty())
                    std::fill(writers.begin(), writers.end(), 2);
                for (const auto& piece : pieces) {
                    const auto pos = coverage.start(piece.wire);
                    if (pos + piece.width() <= writers.size())
                        std::fill_n(writers.begin() + pos, piece.width(), 2);
                }
                return;
            }
            start = coverage.start(*range);
        }
        for (size_t bit = start; bit < start + width; ++bit) {
            if (writers[bit] < 2)
                ++writers[bit];
        }
    };
    // Only ordinary child ports can be limited to fixed lanes. An alias,
    // primitive, ref or inout connection may supply an unmodeled driver.
    auto excludeWire = [&](auto&, const ValueExpressionBase& ref) { localReads_.erase(&ref.symbol); };
    auto exclude = makeVisitor(excludeWire);
    auto childInput = makeVisitor(
        excludeWire, [&](auto&, const CallExpression& call) { call.visit(exclude); },
        [&](auto& v, const RangeSelectExpression& part) {
            if (part.value().kind != ExpressionKind::NamedValue || !directSelectedRange(part))
                v.visitDefault(part);
        },
        [&](auto& v, const ElementSelectExpression& bit) {
            if (bit.value().kind != ExpressionKind::NamedValue || !directSelectedRange(bit))
                v.visitDefault(bit);
        });
    auto visitor = makeVisitor(
        [](auto& v, const GenerateBlockSymbol& block) {
            if (!block.isUninstantiated)
                v.visitDefault(block);
        },
        [&](auto& v, const InstanceSymbol& inst) {
            // The default visitor counts raw Slang output slices as writes.
            // Visit the same normalized binding used by the port graph instead.
            for (const auto* conn : inst.getPortConnections()) {
                const auto* expr = portExpression(inst, *conn);
                if (!expr)
                    continue;
                if (!localReads_.empty()) {
                    const auto* port = conn->port.as_if<PortSymbol>();
                    const auto* assign = expr->as_if<AssignmentExpression>();
                    if (port && port->direction == ArgumentDirection::In)
                        expr->visit(childInput);
                    else if (!port || port->direction != ArgumentDirection::Out || !assign ||
                             !directSelectedRange(assign->left()) || hasNonIdentityConversion(assign->left()))
                        expr->visit(exclude);
                }
                expr->visit(v);
            }
            inst.body.visit(v);
        },
        [&](auto& v, const NetAliasSymbol& alias) {
            if (!localReads_.empty())
                alias.visitExprs(exclude);
            v.visitDefault(alias);
        },
        [&](auto& v, const PrimitiveInstanceSymbol& primitive) {
            if (!localReads_.empty())
                primitive.visitExprs(exclude);
            v.visitDefault(primitive);
        },
        [&](auto& v, const UninstantiatedDefSymbol& unknown) {
            if (!localReads_.empty())
                for (auto* port : unknown.getPortConnections())
                    port->visit(exclude);
            v.visitDefault(unknown);
        },
        [&](auto& v, const ProceduralBlockSymbol& block) {
            if (checkPartialInputs_ && block.getBody().kind == StatementKind::Timed) {
                for (const auto* reg : guaranteedWrites(block.getBody().as<TimedStatement>().stmt, true)) {
                    auto it = driven.find(reg);
                    if (it != driven.end())
                        it->second.proven.assign(it->second.writers.size(), true);
                }
            }
            v.visitDefault(block);
        },
        [&](auto& v, const AssignmentExpression& assignment) {
            write(write, assignment.left());
            v.visitDefault(assignment);
        },
        [&](auto& v, const CallExpression& call) {
            // Ref arguments have no implicit output assignment in the caller.
            if (!call.isSystemCall()) {
                const auto formals = std::get<0>(call.subroutine)->getArguments();
                const auto args = call.arguments();
                for (size_t i = 0; i < std::min(formals.size(), args.size()); ++i) {
                    if (formals[i]->direction == ArgumentDirection::Ref)
                        write(write, *args[i]);
                }
            }
            v.visitDefault(call);
        },
        [&](auto& v, const UnaryExpression& unary) {
            if (unary.op == UnaryOperator::Preincrement || unary.op == UnaryOperator::Postincrement ||
                unary.op == UnaryOperator::Predecrement || unary.op == UnaryOperator::Postdecrement)
                write(write, unary.operand());
            v.visitDefault(unary);
        });
    top.body.visit(visitor);

    // Propagate holes only through a sole writer with required lanes. Constant
    // padding and additional writers stay covered. Each bit can clear once.
    std::vector<Coverage*> pending;
    auto enqueue = [&](Coverage& coverage) {
        if (!coverage.queued && !coverage.copies.empty()) {
            coverage.queued = true;
            pending.push_back(&coverage);
        }
    };
    for (auto& [symbol, coverage] : driven) {
        if (checkPartialInputs_) {
            auto it = activeDrives_.find(symbol);
            if (it != activeDrives_.end()) {
                coverage.proven.resize(coverage.writers.size());
                for (const auto& range : it->second)
                    std::fill(coverage.proven.begin() + range.low, coverage.proven.begin() + range.high + 1, true);
            }
            if (!coverage.proven.empty())
                enqueue(coverage);
        }
        if (std::find(coverage.writers.begin(), coverage.writers.end(), 0) == coverage.writers.end())
            continue;
        enqueue(coverage);
        // Only original holes identify a local wire. A later gap through an
        // uncertain selection must never become an origin in its own right.
        if (symbol->kind != SymbolKind::Net)
            continue;
        const auto& net = symbol->as<NetSymbol>();
        if (net.netType.netKind != NetType::Wire || net.getFirstPortBackref() ||
            !storageElement(net.getType()).isSimpleBitVector())
            continue;
        coverage.origins.resize(coverage.writers.size());
        for (uint32_t bit = 0; bit < coverage.writers.size(); ++bit) {
            if (!coverage.writers[bit])
                coverage.origins[bit] = {symbol, bit};
        }
    }
    while (!pending.empty()) {
        auto& source = *pending.back();
        pending.pop_back();
        source.queued = false;
        // A mux result is undriven only when every candidate lacks a writer.
        // All candidates for a selection belong to the same declaration.
        std::unordered_map<Coverage*, std::vector<uint8_t>> possible;
        for (const auto* link : source.copies) {
            if (!link->runtimeRead)
                continue;
            auto& dest = driven.at(link->destSymbol);
            const auto from = source.start(link->source) + link->sourceOffset;
            const auto to = dest.start(link->dest) + link->destOffset;
            auto& mask = possible[&dest];
            mask.resize(dest.writers.size());
            if (from + link->width > source.writers.size() || to + link->width > mask.size()) {
                std::fill(mask.begin(), mask.end(), 1);
                continue;
            }
            for (uint32_t bit = 0; bit < link->width; ++bit)
                mask[to + bit] |= source.writers[from + bit];
        }
        for (const auto* link : source.copies) {
            auto& dest = driven.at(link->destSymbol);
            const auto from = source.start(link->source) + link->sourceOffset;
            const auto to = dest.start(link->dest) + link->destOffset;
            if (from + link->width > source.writers.size() || to + link->width > dest.writers.size())
                continue;
            for (uint32_t bit = 0; bit < link->width; ++bit) {
                if (!link->runtimeRead && !link->approximate && !source.proven.empty() && source.proven[from + bit] &&
                    dest.writers[to + bit] == 1) {
                    dest.proven.resize(dest.writers.size());
                    if (!dest.proven[to + bit]) {
                        dest.proven[to + bit] = true;
                        enqueue(dest);
                    }
                }
                if (!source.writers[from + bit] && dest.writers[to + bit] == 1 &&
                    (!link->runtimeRead || !possible.at(&dest)[to + bit])) {
                    dest.writers[to + bit] = 0;
                    if (!link->approximate && !link->runtimeRead && !source.origins.empty()) {
                        dest.origins.resize(dest.writers.size());
                        dest.origins[to + bit] = source.origins[from + bit];
                    }
                    enqueue(dest);
                }
            }
        }
    }

    std::unordered_map<const Expression*, std::vector<uint8_t>> possible;
    for (const auto* bindings : {&rangeBindings_, &captureInputs_}) {
        for (const auto& load : *bindings) {
            if (load.kind != ConnectionKind::Approximate || load.isDriver || !load.actual)
                continue;
            const auto it = driven.find(namedBaseSymbol(*load.actual));
            if (it == driven.end())
                continue;
            auto& mask = possible[load.actual];
            mask.resize(load.port.width);
            const auto from = it->second.start(load.wire);
            const auto to = static_cast<size_t>(std::abs(load.portRight.value_or(load.wire.right) - load.wire.right));
            if (to + load.width() > mask.size()) {
                std::fill(mask.begin(), mask.end(), 1);
                continue;
            }
            for (uint32_t bit = 0; bit < load.width(); ++bit)
                mask[to + bit] |= from + bit >= it->second.writers.size() || it->second.writers[from + bit];
        }
    }
    std::unordered_map<const Symbol*, std::vector<bool>> reported;
    // A missing slice beside an untracked operand can be part of a fully
    // floating port. Require a positive driver on the selected lanes.
    auto check = [&](const RangeBinding& load, bool capture) {
        if (load.isDriver || !load.actual)
            return;
        const auto* symbol = namedBaseSymbol(*load.actual);
        const bool eligible =
            checkPartialInputs_ && !capture && load.kind == ConnectionKind::Direct && !load.implicitExtension();
        if (eligible && drivenInputs_.contains(symbol))
            partialInputDrivers_.insert(load.port.fullPath());
        auto it = driven.find(symbol);
        if (it == driven.end())
            return;
        const auto start = it->second.start(load.wire);
        const auto& mask = it->second.writers;
        if (start + load.width() > mask.size())
            return;
        const auto offset = std::abs(load.portRight.value_or(load.wire.right) - load.wire.right);
        if (offset + load.width() > load.port.width)
            return;
        const auto& origins = it->second.origins;
        bool direct = eligible && !origins.empty();
        const auto& proven = it->second.proven;
        if (eligible && !proven.empty() &&
            std::any_of(proven.begin() + start, proven.begin() + start + load.width(), [](bool bit) { return bit; }))
            partialInputDrivers_.insert(load.port.fullPath());
        std::vector<BitRange> missing;
        for (uint32_t bit = 0; bit < load.width(); ++bit) {
            const auto ordinal = offset + bit;
            if (mask[start + bit] || (load.kind == ConnectionKind::Approximate && possible.at(load.actual)[ordinal]))
                continue;
            if (direct && origins[start + bit].wire != it->first)
                direct = false;
            if (missing.empty() || missing.back().high + 1 != ordinal)
                missing.push_back({ordinal, ordinal});
            else
                missing.back().high = ordinal;
        }
        if (missing.empty())
            return;
        if (load.implicitExtension() && load.actual->type->isSigned() && missing.back().high == load.width() - 1)
            missing.back().high = load.port.width - 1;
        const auto path = load.port.fullPath();
        auto& ranges = graph_.undrivenBits[path];
        // One upstream or uncertain operand disqualifies the whole binding,
        // independent of the order in which a concatenation was visited.
        if (!direct)
            graph_.directInputGaps.erase(path);
        else if (ranges.empty())
            graph_.directInputGaps.insert(path);
        ranges.insert(ranges.end(), missing.begin(), missing.end());
        if (!localReads_.empty() && !origins.empty()) {
            for (uint32_t bit = 0; bit < load.width(); ++bit) {
                const auto& origin = origins[start + bit];
                if (localReads_.contains(origin.wire)) {
                    auto& claimed = reported[origin.wire];
                    claimed.resize(driven.at(origin.wire).writers.size());
                    claimed[origin.ordinal] = true;
                }
            }
        }
        if (!capture && load.kind == ConnectionKind::Direct && !origins.empty()) {
            for (uint32_t bit = 0; bit < load.width(); ++bit) {
                const auto& origin = origins[start + bit];
                if (origin.wire)
                    graph_.undrivenOrigins[path][origin.wire->getHierarchicalPath()].push_back(
                        {origin.ordinal, origin.ordinal});
            }
        }
        if (capture)
            graph_.undrivenCaptures.emplace(path, load.port);
    };
    for (const auto& load : rangeBindings_)
        check(load, false);
    for (const auto& load : captureInputs_)
        check(load, true);

    std::erase_if(graph_.directInputGaps, [&](const auto& path) { return !partialInputDrivers_.contains(path); });

    // Report only holes present before propagation. A chain of wire
    // copies must not produce one finding per intermediate declaration.
    for (auto& [wire, reads] : localReads_) {
        const auto& coverage = driven.at(wire);
        if (coverage.origins.empty())
            continue;
        const auto claimed = reported.find(wire);
        mergeBitRanges(reads);
        std::vector<BitRange> missing;
        for (const auto& read : reads) {
            for (auto bit = read.low; bit <= read.high; ++bit) {
                if (coverage.origins[bit].wire == wire && coverage.origins[bit].ordinal == bit &&
                    (claimed == reported.end() || !claimed->second[bit]))
                    missing.push_back({bit, bit});
            }
        }
        if (missing.empty())
            continue;
        const auto path = wire->getHierarchicalPath();
        const auto& net = wire->as<NetSymbol>();
        PortInfo info{path.substr(0, path.rfind('.')), std::string(net.name),    ArgumentDirection::In,
                      net.getType().getBitWidth(),     net.getType().isSigned(), net.location};
        graph_.undrivenNets.emplace(path, info);
        graph_.undrivenBits.emplace(path, std::move(missing));
    }

    // Multiple assignments or port operands can contribute adjacent gaps.
    for (auto& [_, ranges] : graph_.undrivenBits)
        mergeBitRanges(ranges);
    for (auto& [port, wires] : graph_.undrivenOrigins) {
        for (auto& [wire, ranges] : wires)
            mergeBitRanges(ranges);
    }
}

void ConnectionExtractor::resolveConnections() {
    // Group all bindings by their canonical net key
    std::unordered_map<std::string, std::vector<NetBinding*>> canonicalGroups;
    for (auto& [netKey, bindings] : netMap_) {
        std::string canon = findCanonical(netKey);
        for (auto& b : bindings)
            canonicalGroups[canon].push_back(&b);
    }

    std::vector<std::string> boundKeys;
    boundKeys.reserve(netMap_.size());
    for (const auto& [key, _] : netMap_)
        boundKeys.push_back(key);
    std::sort(boundKeys.begin(), boundKeys.end());
    std::unordered_map<std::string, std::vector<std::string>> dynamicMatches;
    auto matchingBoundKeys = [&](const std::string& pattern) -> const std::vector<std::string>& {
        auto [entry, inserted] = dynamicMatches.try_emplace(pattern);
        if (!inserted || !hasDynamicIndex(pattern))
            return entry->second;
        auto& matches = entry->second;
        const std::string prefix = pattern.substr(0, pattern.find("[?]"));
        for (auto it = std::lower_bound(boundKeys.begin(), boundKeys.end(), prefix);
             it != boundKeys.end() && it->starts_with(prefix); ++it) {
            if (!hasDynamicIndex(*it) && dynamicPathMayOverlap(pattern, *it))
                matches.push_back(*it);
        }
        const auto scopeEnd = prefix.rfind("::");
        const size_t signalStart = scopeEnd == std::string::npos ? 0 : scopeEnd + 2;
        for (size_t pos = prefix.size(); pos > signalStart; --pos) {
            if (prefix[pos - 1] != '[' && prefix[pos - 1] != '.')
                continue;
            const std::string ancestor = prefix.substr(0, pos - 1);
            if (std::binary_search(boundKeys.begin(), boundKeys.end(), ancestor) &&
                dynamicPathMayOverlap(pattern, ancestor))
                matches.push_back(ancestor);
        }
        std::sort(matches.begin(), matches.end());
        matches.erase(std::unique(matches.begin(), matches.end()), matches.end());
        return matches;
    };

    std::unordered_map<std::string, std::vector<std::string>> dependencySources;
    for (const auto& [source, dest] : proceduralDependencies_) {
        std::vector<std::string> sources{source};
        std::vector<std::string> destinations{dest};
        if (hasDynamicIndex(source)) {
            const auto& matches = matchingBoundKeys(source);
            sources.insert(sources.end(), matches.begin(), matches.end());
        }
        if (hasDynamicIndex(dest)) {
            const auto& matches = matchingBoundKeys(dest);
            destinations.insert(destinations.end(), matches.begin(), matches.end());
        }
        for (const auto& expandedDest : destinations) {
            const auto destCanon = findCanonical(expandedDest);
            for (const auto& expandedSource : sources) {
                const auto sourceCanon = findCanonical(expandedSource);
                if (sourceCanon != destCanon)
                    dependencySources[destCanon].push_back(sourceCanon);
            }
        }
    }

    // A net narrower than both ports it joins (or a cast in one connection
    // that is) passes only its low bits: record those bits and the net, not
    // a full-width alias.
    auto narrowThroughNet = [](Connection& conn, const NetBinding& driver, const NetBinding& load) {
        if (!driver.narrowestWidth || !load.narrowestWidth || driver.port.fullPath() == load.port.fullPath())
            return;
        const auto& narrow = load.narrowestWidth < driver.narrowestWidth ? load : driver;
        if (narrow.narrowestWidth >= std::min(conn.source.width, conn.dest.width))
            return;
        conn.narrowing = Narrowing{narrow.net, narrow.narrowestWidth, narrow.narrowestWidth < narrow.netWidth};
        conn.sourceBits = BitRange{0, static_cast<int64_t>(narrow.narrowestWidth) - 1};
        conn.destBits = conn.sourceBits;
    };

    for (auto& [canon, bindings] : canonicalGroups) {
        // Collect drivers and loads
        std::vector<const NetBinding*> drivers;
        std::vector<const NetBinding*> loads;

        for (auto* binding : bindings) {
            if (binding->isDriver) {
                drivers.push_back(binding);
            } else {
                loads.push_back(binding);
            }
        }

        // Create connections: each driver connects to each load
        for (auto* driver : drivers) {
            for (auto* load : loads) {
                if (driver->mappedArray && load->mappedArray)
                    continue; // The exact word ranges carry both bit offsets.
                Connection conn;
                conn.source = driver->port;
                conn.dest = load->port;
                if (driver->kind == ConnectionKind::Approximate || load->kind == ConnectionKind::Approximate) {
                    conn.kind = ConnectionKind::Approximate;
                } else {
                    narrowThroughNet(conn, *driver, *load);
                }
                graph_.connections.push_back(conn);
            }
        }

        // Follow combinational data dependencies toward this net's loads.
        // Each source is visited once so reconvergent mux branches and loops
        // do not duplicate edges or turn input nets into aliases.
        std::unordered_set<std::string> visited{canon};
        std::vector<std::string> pending = dependencySources[canon];
        while (!pending.empty()) {
            std::string source = std::move(pending.back());
            pending.pop_back();
            if (!visited.insert(source).second)
                continue;
            if (auto group = canonicalGroups.find(source); group != canonicalGroups.end()) {
                for (auto* driver : group->second) {
                    if (!driver->isDriver)
                        continue;
                    for (auto* load : loads)
                        graph_.connections.push_back({driver->port, load->port, ConnectionKind::Approximate});
                }
            }
            if (auto sources = dependencySources.find(source); sources != dependencySources.end())
                pending.insert(pending.end(), sources->second.begin(), sources->second.end());
        }
    }

    // A runtime selector may name any connected element in its declaration
    // scope. Pair only keys that agree on fixed indices and member names;
    // keep the result approximate because the chosen lane is data-dependent.
    std::set<std::pair<std::string, std::string>> approximatePairs;
    for (const auto& conn : graph_.connections) {
        if (conn.kind == ConnectionKind::Approximate)
            approximatePairs.emplace(conn.source.fullPath(), conn.dest.fullPath());
    }
    auto appendDynamic = [&](const PortInfo& driver, const PortInfo& load, std::optional<BitRange> selected = {},
                             std::optional<int64_t> selector = {}) {
        const auto pair = std::pair{driver.fullPath(), load.fullPath()};
        if (pair.first == pair.second)
            return;
        const bool added = approximatePairs.insert(pair).second;
        if (added)
            graph_.connections.push_back({driver, load, ConnectionKind::Approximate});
        // An earlier coarse dependency for this pair can cover more bits
        // than this selector. Narrow only rows created for selectors alone.
        if (selected && (added || graph_.selectorBits.contains(pair)))
            graph_.selectorBits[pair][selector].push_back(*selected);
    };
    for (const auto& dynamicKey : boundKeys) {
        if (!hasDynamicIndex(dynamicKey))
            continue;
        const auto dynamicGroup = canonicalGroups.find(findCanonical(dynamicKey));
        if (dynamicGroup == canonicalGroups.end())
            continue;
        for (const auto& concreteKey : matchingBoundKeys(dynamicKey)) {
            const auto concreteGroup = canonicalGroups.find(findCanonical(concreteKey));
            if (concreteGroup == canonicalGroups.end() || concreteGroup == dynamicGroup)
                continue;
            for (const auto* dynamicBinding : dynamicGroup->second) {
                for (const auto* concreteBinding : concreteGroup->second) {
                    if (dynamicBinding->isDriver && !concreteBinding->isDriver)
                        appendDynamic(dynamicBinding->port, concreteBinding->port);
                    if (concreteBinding->isDriver && !dynamicBinding->isDriver)
                        appendDynamic(concreteBinding->port, dynamicBinding->port);
                }
            }
        }
    }

    // A selector influences each selected result bit, including through
    // copies and concatenations, but is never an ordinal data connection.
    if (!selectorTargets_.empty()) {
        std::unordered_map<std::string, std::vector<std::string>> incoming;
        std::unordered_set<std::string_view> outgoing;
        for (const auto& link : bitFlowLinks_) {
            incoming[link.dest.baseKey].push_back(link.source.baseKey);
            outgoing.insert(link.source.baseKey);
        }
        std::unordered_map<std::string, std::vector<const PortInfo*>> selectorDrivers, proceduralDrivers;
        std::set<std::tuple<std::string_view, std::string_view, int64_t, int64_t, bool>> seenTargets;
        for (const auto& [key, target, procedural] : selectorTargets_) {
            if (procedural && !outgoing.contains(target.baseKey))
                continue;
            if (!seenTargets.emplace(key, target.baseKey, target.left, target.right, procedural).second)
                continue;
            auto [entry, inserted] = (procedural ? proceduralDrivers : selectorDrivers).try_emplace(key);
            if (inserted) {
                std::vector<std::string> work{key};
                std::unordered_set<std::string> visited, ports;
                while (!work.empty()) {
                    const auto source = std::move(work.back());
                    work.pop_back();
                    if (!visited.insert(source).second)
                        continue;
                    const auto canonical = findCanonical(source);
                    bool driven = false;
                    if (auto group = canonicalGroups.find(canonical); group != canonicalGroups.end()) {
                        for (const auto* driver : group->second) {
                            driven |= driver->isDriver;
                            if (driver->isDriver && ports.insert(driver->port.fullPath()).second)
                                entry->second.push_back(&driver->port);
                        }
                    }
                    // Bridge only the coarse prefix into the bit graph. Walking
                    // precise links as whole nets would reopen masked lanes.
                    if (!procedural) {
                        const auto member = source.rfind('.');
                        if (!driven && member != std::string::npos && member > source.rfind("::"))
                            work.push_back(source.substr(0, member));
                        if (auto it = incoming.find(source); it != incoming.end())
                            work.insert(work.end(), it->second.begin(), it->second.end());
                    }
                    if (auto it = dependencySources.find(canonical); it != dependencySources.end())
                        work.insert(work.end(), it->second.begin(), it->second.end());
                }
            }
            for (const auto* driver : entry->second)
                rangeBindings_.push_back(
                    {*driver, true, target, key, std::nullopt, ConnectionKind::Approximate, nullptr, true});
        }
    }

    // Driver truncation is independent of the position of the surviving
    // bits at the sink. A narrow input expression instead extends there.
    auto appendSelector = [&](const RangeBinding& driver, const RangeBinding& load, BitRange bits,
                              std::optional<int64_t> selector = {}) {
        if (load.implicitExtension() && load.actual->type->isSigned() && bits.high == load.width() - 1)
            bits.high = load.port.width - 1;
        appendDynamic(driver.port, load.port, bits, selector);
    };
    // Another operand can carry the discarded lanes to the same receiver.
    // Decide loss only after collecting the whole pair, including aliases.
    struct PendingLoss {
        int64_t high = -1;
        std::vector<BitRange> exact;
        std::vector<std::pair<size_t, Narrowing>> rows;
    };
    // Keep the preceding site once per driver and conversion. An
    // alternate path may restore only the bits lost at the last step.
    std::map<std::pair<const RangeBinding*, const BitFlowLink*>, const BitFlowLink*> earlierCuts;
    std::map<std::pair<std::string, std::string>, PendingLoss> pendingLosses;
    auto emitRange = [&](Connection conn, const RangeBinding& driver, const RangeBinding& load, bool whole = true,
                         const BitFlowLink* cut = nullptr) {
        if (driver.selector) {
            appendSelector(driver, load, *conn.destBits);
            return;
        }
        if (conn.kind == ConnectionKind::Direct && driver.width() < driver.port.width && !driver.portRight)
            conn.narrowing = Narrowing{hierarchicalNetName(driver.originalKey), driver.width(), false};
        else if (conn.kind == ConnectionKind::Direct && !driver.portRight && driver.width() == driver.port.width &&
                 conn.sourceBits->low == 0 && conn.sourceBits->high + 1 < driver.width()) {
            auto record = [&](const WireRange& net, uint32_t width, bool cast) {
                if (width >= conn.source.width || width >= conn.dest.width)
                    return;
                auto& loss = pendingLosses[{conn.source.fullPath(), conn.dest.fullPath()}];
                loss.rows.emplace_back(graph_.connections.size(),
                                       Narrowing{hierarchicalNetName(net.baseKey), width, cast});
            };
            const uint32_t prefix = cut ? cut->width : driver.width();
            const auto* cast = whole && load.portRight && load.actual
                                   ? load.actual->as_if<slang::ast::ConversionExpression>()
                                   : nullptr;
            const bool portCut = cast && resizesNamedValue(*cast) && cast->type->getBitWidth() < prefix &&
                                 cast->operand().type->getBitWidth() == prefix &&
                                 conn.sourceBits->high + 1 == load.width();
            if (portCut)
                record(load.wire, load.width(), true);
            // Selecting only part of the narrowed value is intentional.
            if (portCut || conn.sourceBits->high + 1 >= prefix) {
                while (cut) {
                    const bool sized = cut->loss == WidthLoss::Cast;
                    record(sized ? cut->source : cut->dest, cut->width, sized);
                    const auto prior = earlierCuts.find({&driver, cut});
                    cut = prior == earlierCuts.end() ? nullptr : prior->second;
                }
            }
        }
        if (load.implicitExtension()) {
            conn.extendedFrom = load.width();
            conn.signExtended = load.actual->type->isSigned();
        }
        if (conn.signExtended && conn.dest.width <= 4096 && conn.destBits->high == conn.extendedFrom - 1) {
            graph_.connections.push_back(conn);
            conn.sourceBits->low = conn.sourceBits->high;
            for (uint32_t bit = conn.extendedFrom; bit < conn.dest.width; ++bit) {
                conn.destBits = BitRange{bit, bit};
                graph_.connections.push_back(conn);
            }
        } else {
            graph_.connections.push_back(std::move(conn));
        }
    };

    // Exact constant slices of the same declared vector can overlap without
    // sharing an identical textual key (`bus` versus `bus[3:0]`).
    std::unordered_map<std::string, std::vector<const RangeBinding*>> rangesByNet;
    for (const auto& binding : rangeBindings_)
        rangesByNet[binding.wire.baseKey].push_back(&binding);
    for (const auto& [_, bindings] : rangesByNet) {
        for (const auto* driver : bindings) {
            if (!driver->isDriver)
                continue;
            for (const auto* load : bindings) {
                if (load->isDriver || driver->originalKey == load->originalKey ||
                    driver->port.fullPath() == load->port.fullPath())
                    continue;
                const int64_t low = std::max(std::min(driver->wire.left, driver->wire.right),
                                             std::min(load->wire.left, load->wire.right));
                const int64_t high = std::min(std::max(driver->wire.left, driver->wire.right),
                                              std::max(load->wire.left, load->wire.right));
                if (low > high)
                    continue;
                auto portBits = [low, high](const RangeBinding& binding) {
                    const auto right = binding.portRight.value_or(binding.wire.right);
                    const auto first = std::abs(low - right);
                    const auto last = std::abs(high - right);
                    return BitRange{std::min(first, last), std::max(first, last)};
                };
                Connection conn;
                conn.source = driver->port;
                conn.dest = load->port;
                conn.kind = driver->kind == ConnectionKind::Approximate || load->kind == ConnectionKind::Approximate
                                ? ConnectionKind::Approximate
                                : ConnectionKind::Direct;
                conn.sourceBits = portBits(*driver);
                conn.destBits = portBits(*load);
                emitRange(std::move(conn), *driver, *load);
            }
        }
    }

    struct BitNode {
        std::string key;
        int64_t bit = 0;
        bool operator==(const BitNode&) const = default;
    };
    struct BitNodeHash {
        size_t operator()(const BitNode& node) const {
            return std::hash<std::string>{}(node.key) ^ (std::hash<int64_t>{}(node.bit) << 1);
        }
    };
    struct BitEdge {
        BitNode dest;
        bool approximate = false;
        bool interesting = false;
        bool control = false;
        uint32_t copyWidth = 0;
        const BitFlowLink* cut = nullptr;
    };
    std::unordered_map<BitNode, std::vector<BitEdge>, BitNodeHash> bitEdges;
    auto wireBit = [](const WireRange& range, uint32_t offset) {
        return range.right + (range.left >= range.right ? static_cast<int64_t>(offset) : -static_cast<int64_t>(offset));
    };
    for (const auto& link : bitFlowLinks_) {
        const bool whole =
            !link.sourceOffset && !link.destOffset &&
            (link.loss != WidthLoss::None || link.width == std::abs(link.source.left - link.source.right) + 1) &&
            link.width == std::abs(link.dest.left - link.dest.right) + 1;
        for (uint32_t i = 0; i < link.width; ++i) {
            BitNode source{link.source.baseKey, wireBit(link.source, link.sourceOffset + (link.control ? 0 : i))};
            BitNode dest{link.dest.baseKey, wireBit(link.dest, link.destOffset + i)};
            bitEdges[std::move(source)].push_back({std::move(dest), link.approximate, link.interesting, link.control,
                                                   whole ? link.width : 0,
                                                   link.loss == WidthLoss::None ? nullptr : &link});
        }
    }

    struct BitConnection {
        const RangeBinding* source = nullptr;
        const RangeBinding* dest = nullptr;
        int64_t sourceBit = 0;
        int64_t destBit = 0;
        bool approximate = false;
        bool whole = false;
        const BitFlowLink* cut = nullptr;
    };
    std::vector<BitConnection> bitConnections;
    auto covers = [](const RangeBinding& binding, int64_t bit) {
        return bit >= std::min(binding.wire.left, binding.wire.right) &&
               bit <= std::max(binding.wire.left, binding.wire.right);
    };
    auto selectedPort = [](const RangeBinding& binding) {
        return (!binding.portRight || binding.actual) && binding.originalKey != binding.wire.baseKey;
    };
    for (const auto& [start, edges] : bitEdges) {
        auto drivers = rangesByNet.find(start.key);
        if (drivers == rangesByNet.end())
            continue;
        for (const auto* driver : drivers->second) {
            if (!driver->isDriver || !covers(*driver, start.bit))
                continue;
            const int64_t sourceBit = std::abs(start.bit - driver->portRight.value_or(driver->wire.right));
            std::vector<BitEdge> pending;
            // A later cut is meaningful only on an intact, ordered prefix.
            // A slice or padding can carry an existing loss, but cannot
            // justify a new one even if a later net is the right width.
            auto follow = [&](BitEdge edge, const BitEdge& state) {
                const auto inputWidth =
                    edge.cut ? std::abs(edge.cut->source.left - edge.cut->source.right) + 1 : edge.copyWidth;
                if (!state.copyWidth || state.copyWidth != inputWidth || state.approximate || edge.approximate) {
                    edge.copyWidth = 0;
                    edge.cut = state.cut;
                } else if (!edge.cut) {
                    edge.cut = state.cut;
                } else if (state.cut) {
                    auto [it, fresh] = earlierCuts.try_emplace(std::pair{driver, edge.cut}, state.cut);
                    if (!fresh && it->second != state.cut)
                        it->second = nullptr;
                }
                edge.approximate |= state.approximate;
                edge.interesting |= state.interesting;
                edge.control |= state.control;
                pending.push_back(std::move(edge));
            };
            BitEdge initial;
            initial.copyWidth = driver->width();
            for (const auto& edge : edges)
                follow(edge, initial);
            std::unordered_map<BitNode, uint8_t, BitNodeHash> visited;
            while (!pending.empty()) {
                BitEdge state = std::move(pending.back());
                pending.pop_back();
                const uint8_t flag = static_cast<uint8_t>(1u << (static_cast<unsigned>(state.control) * 4u +
                                                                 static_cast<unsigned>(state.approximate) * 2u +
                                                                 static_cast<unsigned>(state.interesting)));
                if (visited[state.dest] & flag)
                    continue;
                visited[state.dest] |= flag;
                if (auto loads = rangesByNet.find(state.dest.key); loads != rangesByNet.end()) {
                    for (const auto* load : loads->second) {
                        // Whole copies normally use the alias map, but a port
                        // slice has a distinct key from the wire it selects.
                        if (!state.interesting && !selectedPort(*driver) && !selectedPort(*load))
                            continue;
                        if (load->isDriver || !covers(*load, state.dest.bit) ||
                            driver->port.fullPath() == load->port.fullPath())
                            continue;
                        if (driver->selector || state.control) {
                            const auto bit = std::abs(state.dest.bit - load->portRight.value_or(load->wire.right));
                            const bool knownSource = !driver->selector && sourceBit < driver->port.width &&
                                                     (!driver->implicitExtension() || sourceBit < driver->width());
                            appendSelector(*driver, *load, {bit, bit},
                                           knownSource ? std::optional(sourceBit) : std::nullopt);
                            continue;
                        }
                        bitConnections.push_back({driver, load, sourceBit,
                                                  std::abs(state.dest.bit - load->portRight.value_or(load->wire.right)),
                                                  state.approximate || driver->kind == ConnectionKind::Approximate ||
                                                      load->kind == ConnectionKind::Approximate,
                                                  state.copyWidth != 0, state.cut});
                    }
                }
                if (auto next = bitEdges.find(state.dest); next != bitEdges.end()) {
                    for (const auto& edge : next->second)
                        follow(edge, state);
                }
            }
        }
    }

    for (auto& [_, selectors] : graph_.selectorBits)
        for (auto& [bit, ranges] : selectors)
            mergeBitRanges(ranges);

    // Adjacent pairs at the same displacement share a single range. A
    // 32-bit increment then needs 32 ranges to represent all 528 pairs.
    auto sortKey = [](const BitConnection& connection) {
        return std::tuple{connection.source->port.fullPath(),
                          connection.dest->port.fullPath(),
                          connection.approximate,
                          connection.approximate ? connection.destBit - connection.sourceBit : 0,
                          connection.sourceBit,
                          connection.destBit};
    };
    std::sort(bitConnections.begin(), bitConnections.end(),
              [&](const auto& a, const auto& b) { return sortKey(a) < sortKey(b); });
    bitConnections.erase(std::unique(bitConnections.begin(), bitConnections.end(),
                                     [&](const auto& a, const auto& b) { return sortKey(a) == sortKey(b); }),
                         bitConnections.end());
    for (size_t i = 0; i < bitConnections.size();) {
        size_t end = i + 1;
        bool whole = bitConnections[i].whole;
        const auto* cut = bitConnections[i].cut;
        while (end < bitConnections.size() &&
               bitConnections[end].source->port.fullPath() == bitConnections[i].source->port.fullPath() &&
               bitConnections[end].dest->port.fullPath() == bitConnections[i].dest->port.fullPath() &&
               bitConnections[end].approximate == bitConnections[i].approximate &&
               bitConnections[end].sourceBit == bitConnections[end - 1].sourceBit + 1 &&
               bitConnections[end].destBit == bitConnections[end - 1].destBit + 1) {
            whole &= bitConnections[end].whole;
            // Appended restored bits can coalesce with the low prefix.
            // Verify every bit of the prefix before allowing that boundary.
            if (cut && cut != bitConnections[end].cut && bitConnections[end].sourceBit < cut->width)
                cut = nullptr;
            ++end;
        }
        Connection conn;
        conn.source = bitConnections[i].source->port;
        conn.dest = bitConnections[i].dest->port;
        conn.kind = bitConnections[i].approximate ? ConnectionKind::Approximate : ConnectionKind::Direct;
        conn.sourceBits = BitRange{bitConnections[i].sourceBit, bitConnections[end - 1].sourceBit};
        conn.destBits = BitRange{bitConnections[i].destBit, bitConnections[end - 1].destBit};
        emitRange(std::move(conn), *bitConnections[i].source, *bitConnections[i].dest, whole, cut);
        i = end;
    }

    // A full-width exact row subsumes a coarse direct row for the same
    // endpoints. Keep partial exact rows and approximate rows: they can
    // describe additional flow not covered by the precise mapping.
    std::set<std::pair<std::string, std::string>> fullyMappedPairs;
    for (const auto& conn : graph_.connections) {
        if (!pendingLosses.empty()) {
            if (auto it = pendingLosses.find({conn.source.fullPath(), conn.dest.fullPath()});
                it != pendingLosses.end()) {
                const int64_t high = conn.sourceBits ? conn.sourceBits->high : int64_t(conn.source.width) - 1;
                it->second.high = std::max(it->second.high, high);
                if (conn.kind == ConnectionKind::Direct && conn.sourceBits)
                    it->second.exact.push_back(*conn.sourceBits);
            }
        }
        if (conn.kind != ConnectionKind::Direct || !conn.sourceBits || !conn.destBits || conn.source.width == 0 ||
            conn.dest.width == 0)
            continue;
        if (conn.sourceBits->low == 0 && conn.sourceBits->high == static_cast<int64_t>(conn.source.width) - 1 &&
            conn.destBits->low == 0 && conn.destBits->high == static_cast<int64_t>(conn.dest.width) - 1)
            fullyMappedPairs.emplace(conn.source.fullPath(), conn.dest.fullPath());
    }
    for (auto& [_, loss] : pendingLosses) {
        mergeBitRanges(loss.exact);
        if (loss.exact.size() != 1 || loss.exact.front().low != 0 || loss.exact.front().high != loss.high)
            continue;
        for (auto& [index, narrowing] : loss.rows)
            if (loss.high + 1 == narrowing.width)
                graph_.connections[index].narrowing = std::move(narrowing);
    }
    std::erase_if(graph_.connections, [&](const Connection& conn) {
        return conn.kind == ConnectionKind::Direct && !conn.sourceBits && !conn.destBits &&
               fullyMappedPairs.contains({conn.source.fullPath(), conn.dest.fullPath()});
    });
}

void ConnectionExtractor::populateLineColumn(StyleObservation& obs) const {
    if (!obs.location.valid())
        return;
    const auto* sm = compilation_.getSourceManager();
    if (!sm)
        return;
    obs.lineNumber = static_cast<uint32_t>(sm->getLineNumber(obs.location));
    obs.columnNumber = static_cast<uint32_t>(sm->getColumnNumber(obs.location));
}

void ConnectionExtractor::collectDBaseFromLeaf(std::string_view leaf) {
    // Leaf must be a simple (non-hierarchical) name that ends in `_d`
    // and has at least one character before the `_d` so the base is
    // non-empty.  `_d` alone, `foo._d`, and `_d`-less names are skipped.
    if (leaf.find('.') != std::string_view::npos)
        return;
    if (leaf.size() <= 2 || !leaf.ends_with("_d"))
        return;
    combinational_d_bases_.insert(std::string(leaf.substr(0, leaf.size() - 2)));
}

void ConnectionExtractor::populateLineColumn(SynthRisk& risk) const {
    if (!risk.location.valid())
        return;
    const auto* sm = compilation_.getSourceManager();
    if (!sm)
        return;
    risk.lineNumber = static_cast<uint32_t>(sm->getLineNumber(risk.location));
    risk.columnNumber = static_cast<uint32_t>(sm->getColumnNumber(risk.location));
}

void ConnectionExtractor::collectArrayCombReads(const slang::ast::Expression* expr) {
    if (!expr)
        return;
    // Any unpacked-array element-select read anywhere in this
    // combinational expression marks the array as combinationally read.
    // makeVisitor walks the full sub-expression tree so reads nested in
    // operators, conversions, concatenations, etc. are all covered.
    auto visitor = slang::ast::makeVisitor([&](auto& self, const slang::ast::ElementSelectExpression& sel) {
        std::string rootName;
        bool hasNonConstIndex = false;
        if (resolveArrayElementSelect(&sel, rootName, hasNonConstIndex))
            arrayFacts_[rootName].combRead = true;
        self.visitDefault(sel);
    });
    expr->visit(visitor);
}

void ConnectionExtractor::collectArrayCombReadsInStatement(const slang::ast::Statement& stmt) {
    using SK = slang::ast::StatementKind;
    switch (stmt.kind) {
    case SK::ExpressionStatement: {
        auto& es = stmt.as<slang::ast::ExpressionStatement>();
        if (es.expr.kind != slang::ast::ExpressionKind::Assignment)
            return;
        // Reads live on the RHS; LHS element-select indices are also
        // read positions but for the latch rule only the RHS array
        // fan-out matters.
        collectArrayCombReads(&es.expr.as<slang::ast::AssignmentExpression>().right());
        return;
    }
    case SK::Block:
        collectArrayCombReadsInStatement(stmt.as<slang::ast::BlockStatement>().body);
        return;
    case SK::List:
        for (auto* c : stmt.as<slang::ast::StatementList>().list)
            if (c)
                collectArrayCombReadsInStatement(*c);
        return;
    case SK::Conditional: {
        auto& c = stmt.as<slang::ast::ConditionalStatement>();
        collectArrayCombReadsInStatement(c.ifTrue);
        if (c.ifFalse)
            collectArrayCombReadsInStatement(*c.ifFalse);
        return;
    }
    case SK::Case: {
        auto& cs = stmt.as<slang::ast::CaseStatement>();
        for (const auto& g : cs.items)
            if (g.stmt)
                collectArrayCombReadsInStatement(*g.stmt);
        if (cs.defaultCase)
            collectArrayCombReadsInStatement(*cs.defaultCase);
        return;
    }
    case SK::Timed:
        collectArrayCombReadsInStatement(stmt.as<slang::ast::TimedStatement>().stmt);
        return;
    case SK::ForLoop:
        collectArrayCombReadsInStatement(stmt.as<slang::ast::ForLoopStatement>().body);
        return;
    default:
        return;
    }
}

void ConnectionExtractor::scanClockedArrayWrites(const slang::ast::Statement& stmt,
                                                 std::unordered_set<const slang::ast::Symbol*>& loopVars,
                                                 bool inResetBranch) {
    using SK = slang::ast::StatementKind;
    switch (stmt.kind) {
    case SK::ExpressionStatement: {
        // Writes inside the async-reset clear branch are the reset
        // preset, not the functional next-state -> ignore entirely.
        if (inResetBranch)
            return;
        auto& es = stmt.as<slang::ast::ExpressionStatement>();
        if (es.expr.kind != slang::ast::ExpressionKind::Assignment)
            return;
        auto& a = es.expr.as<slang::ast::AssignmentExpression>();
        std::string rootName;
        bool hasNonConstIndex = false;
        std::vector<const slang::ast::Expression*> nonConstSelectors;
        if (resolveArrayElementSelect(&a.left(), rootName, hasNonConstIndex, &nonConstSelectors)) {
            auto& fact = arrayFacts_[rootName];
            if (!hasNonConstIndex) {
                // Fully constant element write: a fixed single
                // element, neither establishes nor clears the
                // variable-address memory pattern.
                return;
            }
            // A variable-index write whose every non-constant
            // selector is composed solely of loop induction variables
            // sweeps the whole declared extent -> full next-state.
            // Any selector referencing a data signal (register/port)
            // addresses a single data-dependent element -> partial.
            bool allLoopVarOnly = true;
            for (const auto* sel : nonConstSelectors) {
                if (!selectorUsesOnlyLoopVars(*sel, loopVars)) {
                    allLoopVarOnly = false;
                    break;
                }
            }
            if (allLoopVarOnly) {
                fact.clockedFullWrite = true;
            } else if (!fact.clockedVarIdxPartialWrite) {
                fact.clockedVarIdxPartialWrite = true;
                fact.partialWriteLoc = a.left().sourceRange.start();
                const auto* sm = compilation_.getSourceManager();
                if (sm && fact.partialWriteLoc.valid()) {
                    fact.partialWriteLine = static_cast<uint32_t>(sm->getLineNumber(fact.partialWriteLoc));
                    fact.partialWriteCol = static_cast<uint32_t>(sm->getColumnNumber(fact.partialWriteLoc));
                }
            }
            return;
        }
        // Whole-array assignment `arr <= expr` (no element select):
        // a full next-state, clears the latch risk.
        if (a.left().kind == slang::ast::ExpressionKind::NamedValue) {
            auto& named = a.left().as<slang::ast::NamedValueExpression>();
            if (named.symbol.getType().isUnpackedArray())
                arrayFacts_[std::string(named.symbol.name)].clockedFullWrite = true;
        }
        return;
    }
    case SK::Block:
        scanClockedArrayWrites(stmt.as<slang::ast::BlockStatement>().body, loopVars, inResetBranch);
        return;
    case SK::List:
        for (auto* c : stmt.as<slang::ast::StatementList>().list)
            if (c)
                scanClockedArrayWrites(*c, loopVars, inResetBranch);
        return;
    case SK::Conditional: {
        auto& c = stmt.as<slang::ast::ConditionalStatement>();
        // `if (!rst_n) <reset> else <normal>`: the true branch is the
        // async-reset clear path. Mark it so its writes are ignored
        // while the else branch carries the functional next-state.
        bool resetCond = !inResetBranch && conditionReferencesReset(c.conditions);
        scanClockedArrayWrites(c.ifTrue, loopVars, inResetBranch || resetCond);
        if (c.ifFalse)
            scanClockedArrayWrites(*c.ifFalse, loopVars, inResetBranch);
        return;
    }
    case SK::Case: {
        auto& cs = stmt.as<slang::ast::CaseStatement>();
        for (const auto& g : cs.items)
            if (g.stmt)
                scanClockedArrayWrites(*g.stmt, loopVars, inResetBranch);
        if (cs.defaultCase)
            scanClockedArrayWrites(*cs.defaultCase, loopVars, inResetBranch);
        return;
    }
    case SK::Timed:
        scanClockedArrayWrites(stmt.as<slang::ast::TimedStatement>().stmt, loopVars, inResetBranch);
        return;
    case SK::ForLoop: {
        // Bring the loop's induction variables into scope for the
        // body so arr[y][x] sweeps register-file writes are seen as
        // full-extent. Remove them again on the way out.
        auto& fl = stmt.as<slang::ast::ForLoopStatement>();
        std::vector<const slang::ast::Symbol*> added;
        for (const auto* lv : fl.loopVars) {
            if (lv && loopVars.insert(lv).second)
                added.push_back(lv);
        }
        scanClockedArrayWrites(fl.body, loopVars, inResetBranch);
        for (const auto* lv : added)
            loopVars.erase(lv);
        return;
    }
    default:
        return;
    }
}

// --trace: which input/inout ports each output port of `inst` can depend on.
// Assignments and initializers form units whose writes depend on all
// their reads. Complex processes stay together. Each child passes its
// own summary through. An output is left out -- unknown, so the
// trace keeps following it -- when its cone reaches anything not modeled:
// a hierarchical or interface reference, a user subroutine call, a child
// without a summary or a child inout/ref connection, a signal with no
// driver found here, or the instance has a gate primitive, instance array,
// checker, undefined module or a port without a plain internal signal.
//
// The work is linear in the size of the body times inputs/64: a node per
// signal and per unit, a bit set per node, and set unions along the edges
// until nothing changes. Child outputs with the same input set share one
// node, so a wide child does not add outputs x inputs edges.
void ConnectionExtractor::summarizePortDependencies(const slang::ast::InstanceSymbol& inst,
                                                    const std::string& instPath) {
    using namespace slang::ast;
    // Edge y -> x: x can depend on y. Bit 0 of a node's set is "unknown";
    // bit b >= 1 is the input/inout port with PortDependencies::inputBit b.
    // A full-word move keeps the ordinal of each data bit. Selectors and
    // computations break alignment, but a fixed read still bounds the input.
    struct Edge {
        uint32_t next;
        uint32_t alignedWidth = 0;
        BitRange read{0, 4095};
    };
    constexpr uint32_t passthrough = UINT32_MAX;
    std::vector<std::vector<Edge>> dependents;
    std::vector<char> unknown, external;
    std::vector<uint32_t> driven;
    std::unordered_map<const Symbol*, uint32_t> signalNode;
    auto newNode = [&] {
        dependents.emplace_back();
        unknown.push_back(0);
        driven.push_back(0);
        external.push_back(0);
        return static_cast<uint32_t>(dependents.size() - 1);
    };
    auto nodeOf = [&](const Symbol& sym) {
        const auto [it, inserted] = signalNode.try_emplace(&sym, 0);
        if (inserted)
            it->second = newNode();
        return it->second;
    };

    PortDependencies deps;
    struct Copy {
        uint32_t source;
        BitRange bits;
    };
    std::unordered_map<uint32_t, std::string> inputs;
    std::unordered_map<uint32_t, Copy> copies;
    struct Seed {
        uint32_t node;
        size_t bit;
        uint32_t width;
    };
    struct Output {
        std::string name;
        uint32_t node, width;
    };
    std::vector<Seed> inputSeeds;
    std::vector<Output> outputNodes;
    bool supported = true;
    for (const auto* member : inst.body.getPortList()) {
        if (member->kind != SymbolKind::Port) {
            if (member->kind != SymbolKind::InterfacePort)
                supported = false; // a multi-port `.p({a, b})`
            continue;
        }
        const auto& port = member->as<PortSymbol>();
        if (!port.internalSymbol) { // a non-ANSI port with an explicit expression
            supported = supported && port.direction == ArgumentDirection::Out;
            continue;
        }
        const auto node = nodeOf(*port.internalSymbol);
        const auto width = port.getType().isIntegral() ? port.getType().getBitWidth() : 0;
        if (port.direction == ArgumentDirection::Out) {
            outputNodes.emplace_back(std::string(port.name), node, width);
        } else {
            // An inout is driven from outside, and may also be written here.
            const size_t bit = deps.inputBit.size() + 1;
            deps.inputBit.emplace(std::string(port.name), bit);
            inputSeeds.emplace_back(node, bit, width);
            external[node] = 1;
            if (port.direction == ArgumentDirection::In)
                inputs.emplace(node, port.name);
        }
    }

    // A variable declared inside a procedural block (a loop index, an
    // automatic temporary) is part of its unit, so it is not tracked.
    auto isBlockLocal = [](const Symbol& sym) {
        const auto* scope = sym.getParentScope();
        return scope && scope->asSymbol().kind == SymbolKind::StatementBlock;
    };
    auto ordinal = [](const Symbol& symbol, const WireRange& wire) -> std::optional<int64_t> {
        if (!symbol.isValue())
            return std::nullopt;
        const auto& type = symbol.as<ValueSymbol>().getType();
        if (!type.isSimpleBitVector() && type.getCanonicalType().kind != SymbolKind::PackedStructType)
            return std::nullopt;
        const auto range = type.getFixedRange();
        if (!range.containsPoint(wire.left) || !range.containsPoint(wire.right))
            return std::nullopt;
        return std::abs(wire.right - range.right);
    };
    // Only a whole signal or a whole packed-array word can preserve
    // positions. A dynamic address is a separate, unrestricted read.
    auto wordBase = [](const Expression& expr) -> const NamedValueExpression* {
        if (const auto* sel = expr.as_if<ElementSelectExpression>(); sel && sel->value().type->isPackedArray())
            return sel->value().as_if<NamedValueExpression>();
        return expr.as_if<NamedValueExpression>();
    };
    std::unordered_set<const NamedValueExpression*> alignedReads;
    auto markData = [&](auto&& self, const Expression& expr, uint32_t width) -> void {
        const auto& data = expr.unwrapImplicitConversions();
        if (data.type->getBitWidth() != width || !data.type->isIntegral())
            return;
        if (const auto* mux = data.as_if<ConditionalExpression>()) {
            self(self, mux->left(), width);
            self(self, mux->right(), width);
        } else if (const auto* ref = wordBase(data))
            alignedReads.insert(ref);
    };
    auto collectReads = [&](const auto& tree, uint32_t reader, uint32_t width = 0) {
        auto readSlice = [&](const Expression& expr, const Expression& base) {
            if (!recordTrace_ || !base.as_if<NamedValueExpression>() || !base.type->isIntegral() ||
                base.type->getBitWidth() > 4096)
                return false;
            const auto& sym = base.as<NamedValueExpression>().symbol;
            if (isBlockLocal(sym) || (sym.kind != SymbolKind::Variable && sym.kind != SymbolKind::Net))
                return false;
            const auto size = expr.type->getBitWidth();
            const auto range = resolveWireRange(expr, instPath, size);
            const auto low = range ? ordinal(sym, *range) : std::nullopt;
            if (!low || *low + size > base.type->getBitWidth())
                return false;
            dependents[nodeOf(sym)].push_back({reader, 0, {*low, *low + size - 1}});
            return true;
        };
        auto visitor = makeVisitor(
            [&](auto& v, const MemberAccessExpression& expr) {
                if (expr.member.kind != SymbolKind::Field || !readSlice(expr, expr.value()))
                    v.visitDefault(expr);
            },
            [&](auto& v, const ElementSelectExpression& expr) {
                if (!expr.value().type->isSimpleBitVector() || !readSlice(expr, expr.value()))
                    v.visitDefault(expr);
            },
            [&](auto& v, const RangeSelectExpression& expr) {
                if (!expr.value().type->isSimpleBitVector() || !readSlice(expr, expr.value()))
                    v.visitDefault(expr);
            },
            [&](auto&, const NamedValueExpression& ref) {
                switch (ref.symbol.kind) {
                case SymbolKind::Parameter:
                case SymbolKind::TypeParameter:
                case SymbolKind::EnumValue:
                case SymbolKind::Specparam:
                case SymbolKind::Genvar:
                    return;
                default:
                    if (!isBlockLocal(ref.symbol))
                        dependents[nodeOf(ref.symbol)].push_back({reader, alignedReads.contains(&ref) ? width : 0});
                }
            },
            [&](auto&, const HierarchicalValueExpression&) { unknown[reader] = 1; },
            [&](auto&, const ArbitrarySymbolExpression&) { unknown[reader] = 1; },
            [&](auto& v, const CallExpression& call) {
                if (!call.isSystemCall() && !scalarBinaryFunction(call))
                    unknown[reader] = 1;
                v.visitDefault(call);
            });
        tree.visit(visitor);
        alignedReads.clear();
    };
    // The signals an lvalue writes: selects and members write their base.
    std::function<void(const Expression&, uint32_t)> addWrites = [&](const Expression& lhs, uint32_t writer) {
        switch (lhs.kind) {
        case ExpressionKind::NamedValue:
            if (const auto& sym = lhs.as<NamedValueExpression>().symbol; !isBlockLocal(sym)) {
                const auto node = nodeOf(sym);
                dependents[writer].push_back({node, passthrough});
                ++driven[node];
            }
            return;
        case ExpressionKind::ElementSelect:
            return addWrites(lhs.as<ElementSelectExpression>().value(), writer);
        case ExpressionKind::RangeSelect:
            return addWrites(lhs.as<RangeSelectExpression>().value(), writer);
        case ExpressionKind::MemberAccess:
            return addWrites(lhs.as<MemberAccessExpression>().value(), writer);
        case ExpressionKind::Conversion:
            return addWrites(lhs.as<ConversionExpression>().operand(), writer);
        case ExpressionKind::Concatenation:
            for (const auto* operand : lhs.as<ConcatenationExpression>().operands())
                addWrites(*operand, writer);
            return;
        default:
            unknown[writer] = 1; // e.g. a streaming concatenation
        }
    };
    auto addUnit = [&](const auto& tree, bool* mayExit = nullptr) {
        const auto unit = newNode();
        const AssignmentExpression* move = nullptr;
        size_t writes = 0;
        auto visitor = makeVisitor(
            [&](auto&, const DisableStatement&) {
                if (mayExit)
                    *mayExit = true;
            },
            [&](auto& v, const AssignmentExpression& assign) {
                ++writes;
                move = &assign;
                addWrites(assign.left(), unit);
                v.visitDefault(assign);
            },
            [&](auto& v, const UnaryExpression& unary) {
                if (unary.op == UnaryOperator::Preincrement || unary.op == UnaryOperator::Predecrement ||
                    unary.op == UnaryOperator::Postincrement || unary.op == UnaryOperator::Postdecrement) {
                    ++writes;
                    addWrites(unary.operand(), unit);
                }
                v.visitDefault(unary);
            });
        tree.visit(visitor);
        uint32_t width = 0;
        if (recordTrace_ && writes == 1 && move && !move->isCompound() && !move->isLValueArg() &&
            move->left().type->isIntegral()) {
            if (const auto* target = wordBase(move->left())) {
                width = move->left().type->getBitWidth();
                alignedReads.insert(target); // the destination also appears in the read walk
                markData(markData, move->right(), width);
            }
        }
        collectReads(tree, unit, width);
        return unit;
    };
    // Separate sibling writes only when every statement is a simple
    // assignment (optionally guarded). Named intermediates still connect
    // the units. Local temporaries and side effects require one unit.
    auto splitProcess = [&](const ProceduralBlockSymbol& block) {
        const bool ff = block.procedureKind == ProceduralBlockKind::AlwaysFF;
        if (!recordTrace_ || (!ff && block.procedureKind != ProceduralBlockKind::AlwaysComb))
            return false;
        const auto* timed = block.getBody().as_if<TimedStatement>();
        const Statement* body = timed ? &timed->stmt : &block.getBody();
        if (const auto* scope = body->as_if<BlockStatement>())
            body = &scope->body;
        const auto* list = body->as_if<StatementList>();
        if (!list || list->list.size() < 2 || list->list.size() > 128)
            return false;
        const Symbol* first = nullptr;
        bool distinct = false;
        for (const auto* stmt : list->list) {
            if (!stmt)
                return false;
            if (const auto* cond = stmt->as_if<ConditionalStatement>()) {
                if (cond->ifFalse || cond->conditions.size() != 1 || cond->conditions.front().pattern)
                    return false;
                stmt = &cond->ifTrue;
            }
            const auto* assign = singleAssignment(*stmt, ff);
            if (!assign || assign->left().kind != ExpressionKind::NamedValue)
                return false;
            const auto* sym = namedBaseSymbol(assign->left());
            distinct |= first && first != sym;
            first = sym;
        }
        if (!distinct)
            return false;
        bool safe = true;
        auto check = makeVisitor([&](auto&, const NamedValueExpression& ref) { safe &= !isBlockLocal(ref.symbol); },
                                 [&](auto&, const CallExpression&) { safe = false; },
                                 [&](auto& self, const UnaryExpression& op) {
                                     safe &= !OpInfo::isLValue(op.op);
                                     self.visitDefault(op);
                                 },
                                 [&](auto& self, const AssignmentExpression& assign) {
                                     if (assign.isLValueArg() || assign.isCompound())
                                         safe = false;
                                     self.visitDefault(assign);
                                 });
        block.getBody().visit(check);
        if (!safe)
            return false;
        for (const auto* stmt : list->list) {
            const auto unit = addUnit(*stmt);
            if (timed)
                collectReads(timed->timing, unit);
        }
        return true;
    };
    // An output or inout connection is an implied assignment to the net.
    auto connectedNet = [](const Expression& expr) -> const Expression& {
        return expr.kind == ExpressionKind::Assignment ? expr.as<AssignmentExpression>().left() : expr;
    };
    struct Segment {
        uint32_t source;
        BitRange input, output;
    };
    struct Slices {
        int64_t width;
        std::vector<BitRange> writes;
        std::vector<Segment> segments;
        size_t mergedWrites = 0;
    };
    std::unordered_map<uint32_t, Slices> slices;
    // Project a child summary only through width-preserving, fixed pin
    // bindings. Unknown pins retain the existing whole-port dependency.
    auto pinSlice = [&](const PortSymbol& port, const Expression& expr) -> std::optional<Copy> {
        const auto width = port.getType().getBitWidth();
        const auto* symbol = namedBaseSymbol(expr);
        if (!symbol || !width || width > 4096 || expr.type->getBitWidth() != width || hasNonIdentityConversion(expr))
            return std::nullopt;
        if (auto range = resolveWireRange(expr, instPath, width)) {
            if (auto low = ordinal(*symbol, *range))
                return Copy{nodeOf(*symbol), {*low, *low + width - 1}};
        }
        return std::nullopt;
    };
    auto recordChild = [&](const PortDependencies& child, const std::unordered_map<size_t, Copy>& pins,
                           const PortSymbol& port, const Expression& expr) {
        const auto target = pinSlice(port, expr);
        if (!target)
            return;
        const auto width = namedBaseSymbol(expr)->as<ValueSymbol>().getType().getBitWidth();
        if (width > 4096 || target->bits.high >= width)
            return;
        auto& parts = slices[target->source];
        parts.width = width;
        auto append = [&](const PortDependencies::Route& route) {
            const auto pin = pins.find(route.inputBit);
            if (pin == pins.end() || route.input.high >= pin->second.bits.width() ||
                route.output.high >= target->bits.width())
                return false;
            const auto from = pin->second.bits.low;
            const auto to = target->bits.low;
            parts.segments.push_back({pin->second.source,
                                      {from + route.input.low, from + route.input.high},
                                      {to + route.output.low, to + route.output.high}});
            return true;
        };
        const std::string name(port.name);
        if (auto mapped = child.routes.find(name); mapped != child.routes.end()) {
            for (const auto& route : mapped->second)
                if (!append(route))
                    return;
        } else if (auto it = child.copies.find(name); it != child.copies.end()) {
            const auto& copy = it->second;
            if (copy.inputBits.width() != target->bits.width() ||
                !append({child.inputBit.at(copy.input), copy.inputBits, {0, target->bits.high - target->bits.low}}))
                return;
        } else
            return;
        parts.writes.push_back(target->bits);
    };
    auto addChild = [&](const InstanceSymbol& child) {
        const auto summary = portSummaries_.find(&child);
        const PortDependencies* childDeps = summary == portSummaries_.end() ? nullptr : summary->second;
        std::vector<std::pair<size_t, uint32_t>> inputConns; // child input bit -> node reading its connection
        std::unordered_map<size_t, Copy> pins;
        std::vector<std::pair<const PortSymbol*, const Expression*>> childOutputs;
        for (const auto* conn : child.getPortConnections()) {
            const auto* expr = portExpression(child, *conn);
            if (conn->port.kind != SymbolKind::Port || !expr)
                continue;
            const auto& port = conn->port.as<PortSymbol>();
            if (port.direction == ArgumentDirection::Out) {
                childOutputs.emplace_back(&port, expr);
                continue;
            }
            const auto reader = newNode();
            const auto width = port.getType().getBitWidth();
            if (recordTrace_ && port.direction == ArgumentDirection::In)
                if (const auto* ref = expr->as_if<NamedValueExpression>(); ref && ref->type->getBitWidth() == width)
                    alignedReads.insert(ref);
            collectReads(*expr, reader, width);
            if (childDeps)
                if (const auto bit = childDeps->inputBit.find(std::string(port.name));
                    bit != childDeps->inputBit.end()) {
                    inputConns.emplace_back(bit->second, reader);
                    if (recordTrace_ && port.direction == ArgumentDirection::In)
                        if (const auto pin = pinSlice(port, *expr))
                            pins.emplace(bit->second, *pin);
                }
            if (port.direction != ArgumentDirection::In) { // inout / ref: the child may drive it too
                const auto writer = newNode();
                unknown[writer] = 1;
                addWrites(connectedNet(*expr), writer);
            }
        }
        std::map<std::vector<uint64_t>, uint32_t> groups; // child input set -> node
        for (const auto& [port, expr] : childOutputs) {
            const std::vector<uint64_t>* bits = nullptr;
            if (childDeps)
                if (const auto out = childDeps->outputs.find(std::string(port->name)); out != childDeps->outputs.end())
                    bits = &out->second;
            const PortDependencies::Windows* limits = nullptr;
            if (bits && !childDeps->windows.empty()) {
                const auto it = childDeps->windows.find(std::string(port->name));
                if (it != childDeps->windows.end())
                    limits = &it->second;
            }
            uint32_t writer = 0;
            if (!bits) {
                writer = newNode();
                unknown[writer] = 1;
            } else if (!limits && groups.contains(*bits)) {
                writer = groups.at(*bits);
            } else {
                writer = newNode();
                if (!limits)
                    groups.emplace(*bits, writer);
                portDependencyWork_ += inputConns.size();
                for (const auto& [bit, reader] : inputConns) {
                    if (!PortDependencies::has(*bits, bit))
                        continue;
                    Edge edge{writer};
                    if (limits && limits->contains(bit)) {
                        const auto& window = limits->at(bit);
                        edge.read = window.bits;
                        const auto& net = connectedNet(*expr);
                        if (window.aligned && net.kind == ExpressionKind::NamedValue &&
                            net.type->getBitWidth() == port->getType().getBitWidth())
                            edge.alignedWidth = net.type->getBitWidth();
                    }
                    dependents[reader].push_back(edge);
                }
            }
            addWrites(connectedNet(*expr), writer);
            if (recordTrace_ && childDeps && bits)
                recordChild(*childDeps, pins, *port, connectedNet(*expr));
        }
    };

    // A direct copy of a constant input slice preserves ordinal positions.
    // Keep the whole-port summary for expressions or multiple writers.
    auto recordCopy = [&](const ValueSymbol& target, const Expression& rhs) {
        const auto* source = namedBaseSymbol(rhs);
        if (!source || !source->isValue() || hasNonIdentityConversion(rhs))
            return;
        const auto& type = source->as<ValueSymbol>().getType();
        if (!type.isSimpleBitVector() && type.getCanonicalType().kind != SymbolKind::PackedStructType)
            return;
        const auto width = target.getType().getBitWidth();
        const auto range = resolveWireRange(rhs, instPath, width);
        if (!range)
            return;
        const auto low = std::abs(range->right - type.getFixedRange().right);
        if (low + width <= type.getBitWidth())
            copies[nodeOf(target)] = {nodeOf(*source), {low, low + width - 1}};
    };
    auto recordSlices = [&](const Symbol& target, int64_t low, const Expression& rhs) {
        const auto span = traceLinks_.find(&rhs);
        if (span == traceLinks_.end() || !target.isValue())
            return;
        const auto width = target.as<ValueSymbol>().getType().getBitWidth();
        const auto end = low + rhs.type->getBitWidth();
        if (width > 4096 || end > width || end <= low)
            return;
        const auto targetNode = nodeOf(target);
        auto& parts = slices[targetNode];
        parts.width = width;
        for (size_t i = span->second.begin; i < span->second.end; ++i) {
            const auto& link = bitFlowLinks_[i];
            if (link.destSymbol != &target || !link.sourceSymbol)
                return;
            const auto start = ordinal(*link.sourceSymbol, link.source);
            if (!start)
                return;
            const int64_t from = *start + link.sourceOffset;
            const int64_t to = low + link.destOffset;
            if (to + link.width > end ||
                from + link.width > link.sourceSymbol->as<ValueSymbol>().getType().getBitWidth())
                return;
            parts.segments.push_back(
                {nodeOf(*link.sourceSymbol), {from, from + link.width - 1}, {to, to + link.width - 1}});
        }
        parts.writes.push_back({low, end - 1});
        // A complete block mapping accounts for every write to this target.
        parts.mergedWrites += span->second.mergedWrites;
    };
    auto recordAssignment = [&](const Expression& expr) {
        const auto* assign = expr.as_if<AssignmentExpression>();
        if (!assign || assign->isCompound())
            return;
        const auto& lhs = assign->left();
        if (lhs.kind == ExpressionKind::NamedValue)
            recordCopy(lhs.as<NamedValueExpression>().symbol, assign->right());
        if (!recordTrace_)
            return;
        const auto* target = namedBaseSymbol(lhs);
        const auto range = resolveWireRange(lhs, instPath, lhs.type->getBitWidth());
        if (target && range) {
            if (auto low = ordinal(*target, *range))
                recordSlices(*target, *low, assign->right());
        }
    };
    // A single-edge capture is a trace route only. It cannot create a
    // combinational link or prove the identity required by SGDC.
    auto recordCapture = [&](const TimedStatement& timed) {
        const auto* event = timed.timing.as_if<SignalEventControl>();
        if (!event || event->iffCondition || event->edge == EdgeKind::None)
            return;
        const auto* clock = event->expr.as_if<NamedValueExpression>();
        const auto* assign = singleAssignment(timed.stmt, true);
        if (!clock || !clock->type->isScalar() || !inputs.contains(nodeOf(clock->symbol)) || !assign ||
            hasNonIdentityConversion(assign->right()))
            return;
        const auto* target = assign->left().as_if<NamedValueExpression>();
        if (!target || !target->type->isSimpleBitVector() || target->symbol.isConnectedToRefPort() ||
            driven[nodeOf(target->symbol)] != 1)
            return;
        const int64_t width = target->type->getBitWidth();
        if (width <= 1 || width > 4096)
            return;
        Slices capture{width, {{0, width - 1}}, {}};
        int64_t remaining = width;
        auto append = [&](auto&& self, const Expression& value) -> bool {
            if (const auto* concat = value.as_if<ConcatenationExpression>()) {
                for (const auto* part : concat->operands())
                    if (!part || !self(self, *part))
                        return false;
                return true;
            }
            const auto* source = namedBaseSymbol(value);
            const auto size = value.type->getBitWidth();
            if (!source || !size || size > remaining || !inputs.contains(nodeOf(*source)))
                return false;
            const auto wire = resolveWireRange(value, instPath, size);
            const auto low = wire ? ordinal(*source, *wire) : std::nullopt;
            if (!low)
                return false;
            remaining -= size;
            capture.segments.push_back({nodeOf(*source), {*low, *low + size - 1}, {remaining, remaining + size - 1}});
            return true;
        };
        if (!append(append, assign->right().unwrapImplicitConversions()) || remaining)
            return;
        // A clock transition can update every output bit.
        const auto clk = nodeOf(clock->symbol);
        for (int64_t bit = 0; bit < width; ++bit)
            capture.segments.push_back({clk, {0, 0}, {bit, bit}});
        slices.try_emplace(nodeOf(target->symbol), std::move(capture));
    };
    const TimedStatement* capture = nullptr;
    size_t processes = 0;
    std::function<void(const Scope&)> walk = [&](const Scope& scope) {
        for (const auto& member : sv_cdccheck::instanceMembers(scope)) {
            switch (member.kind) {
            case SymbolKind::ContinuousAssign: {
                const auto& expr = member.as<ContinuousAssignSymbol>().getAssignment();
                addUnit(expr);
                recordAssignment(expr);
                break;
            }
            case SymbolKind::ProceduralBlock: {
                const auto& block = member.as<ProceduralBlockSymbol>();
                // A disable can bypass even a top-level assignment.
                bool mayExit = false;
                if (!splitProcess(block))
                    addUnit(block.getBody(), &mayExit);
                ++processes;
                if (recordTrace_ && !mayExit && block.procedureKind == ProceduralBlockKind::AlwaysFF)
                    capture = block.getBody().as_if<TimedStatement>();
                if (!mayExit && block.procedureKind == ProceduralBlockKind::AlwaysComb) {
                    if (const auto it = traceBlocks_.find(&block.getBody()); it != traceBlocks_.end()) {
                        for (const auto* result : it->second)
                            recordSlices(result->as<NamedValueExpression>().symbol, 0, *result);
                        break;
                    }
                    // Only unconditional statements. Conditions can read
                    // other lanes of the same input as the data expression.
                    auto collect = [&](auto&& self, const Statement& stmt) -> void {
                        if (stmt.kind == StatementKind::Block)
                            self(self, stmt.as<BlockStatement>().body);
                        else if (stmt.kind == StatementKind::List) {
                            for (const auto* child : stmt.as<StatementList>().list)
                                if (child)
                                    self(self, *child);
                        } else if (singleAssignment(stmt))
                            recordAssignment(stmt.as<ExpressionStatement>().expr);
                    };
                    collect(collect, block.getBody());
                }
                break;
            }
            case SymbolKind::Net:
            case SymbolKind::Variable:
                if (const auto* init = member.as<ValueSymbol>().getInitializer()) {
                    if (member.kind == SymbolKind::Net) {
                        recordCopy(member.as<ValueSymbol>(), *init);
                        if (recordTrace_)
                            recordSlices(member, 0, *init);
                    }
                    const auto unit = addUnit(*init);
                    const auto node = nodeOf(member);
                    dependents[unit].push_back({node});
                    ++driven[node];
                }
                break;
            case SymbolKind::GenerateBlock:
                if (!member.as<GenerateBlockSymbol>().isUninstantiated)
                    walk(member.as<GenerateBlockSymbol>());
                break;
            case SymbolKind::GenerateBlockArray:
                for (const auto& block : member.as<GenerateBlockArraySymbol>().members())
                    if (block.kind == SymbolKind::GenerateBlock && !block.as<GenerateBlockSymbol>().isUninstantiated)
                        walk(block.as<GenerateBlockSymbol>());
                break;
            case SymbolKind::Instance:
                addChild(member.as<InstanceSymbol>());
                break;
            case SymbolKind::PrimitiveInstance:
            case SymbolKind::CheckerInstance:
            case SymbolKind::UninstantiatedDef: // e.g. an unknown module under --ignore-unknown-modules
                supported = false;
                break;
            default:
                break;
            }
        }
    };
    walk(inst.body);
    if (!supported)
        return;
    // Additional processes can hide a writer behind a task or force.
    if (capture && processes == 1 && std::ranges::none_of(signalNode, [&](const auto& entry) {
            return traceHierarchicalRefs_.contains(entry.first);
        }))
        recordCapture(*capture);

    // Seed the inputs and everything not modeled, then push sets along the
    // edges until they stop growing.
    const size_t words = (deps.inputBit.size() + 1 + 63) / 64;
    std::vector<std::vector<uint64_t>> sets(dependents.size());
    std::vector<char> queued(dependents.size(), 0);
    std::deque<uint32_t> queue;
    auto seed = [&](uint32_t node, size_t bit) {
        if (sets[node].empty())
            sets[node].assign(words, 0);
        sets[node][bit / 64] |= uint64_t{1} << (bit % 64);
        if (!queued[node]) {
            queued[node] = 1;
            queue.push_back(node);
        }
    };
    for (const auto& in : inputSeeds)
        seed(in.node, in.bit);
    for (const auto& [sym, node] : signalNode)
        if (!driven[node] && !external[node])
            unknown[node] = 1; // undriven here, or driven by something not modeled
    for (uint32_t node = 0; node < dependents.size(); ++node)
        if (unknown[node])
            seed(node, 0);

    // shortcut: a design-wide budget on set-union work; past it, the
    // instances left have no summary, so --trace follows all their outputs.
    constexpr size_t kWorkBudget = size_t{1} << 28;
    while (!queue.empty()) {
        const auto node = queue.front();
        queue.pop_front();
        queued[node] = 0;
        for (const auto& edge : dependents[node]) {
            const auto next = edge.next;
            portDependencyWork_ += words;
            if (portDependencyWork_ > kWorkBudget)
                return;
            if (sets[next].empty())
                sets[next].assign(words, 0);
            bool grew = false;
            for (size_t w = 0; w < words; ++w) {
                const auto merged = sets[next][w] | sets[node][w];
                grew = grew || merged != sets[next][w];
                sets[next][w] = merged;
            }
            if (grew && !queued[next]) {
                queued[next] = 1;
                queue.push_back(next);
            }
        }
    }

    // Follow the same edges for each wide input. Merge all paths before
    // publishing a bound. One unrestricted control use defeats alignment.
    if (recordTrace_ &&
        std::ranges::none_of(signalNode, [&](const auto& e) { return traceHierarchicalRefs_.contains(e.first); })) {
        using Window = PortDependencies::Window;
        std::vector<std::optional<Window>> seen(dependents.size());
        for (const auto& [input, bit, width] : inputSeeds) {
            if (!inputs.contains(input) || driven[input] || width <= 1 || width > 4096)
                continue;
            traceWork_ += seen.size() + outputNodes.size();
            if (traceWork_ > kWorkBudget)
                break;
            std::ranges::fill(seen, std::nullopt);
            seen[input] = Window{{0, width - 1}, true};
            queue.push_back(input);
            while (!queue.empty() && traceWork_ <= kWorkBudget) {
                const auto node = queue.front();
                queue.pop_front();
                queued[node] = 0;
                traceWork_ += dependents[node].size();
                for (const auto& edge : dependents[node]) {
                    auto value = *seen[node];
                    if (value.aligned) {
                        value.bits.low = std::max(value.bits.low, edge.read.low);
                        value.bits.high = std::min(value.bits.high, edge.read.high);
                        if (value.bits.low > value.bits.high)
                            continue;
                        value.aligned = edge.alignedWidth == passthrough || edge.alignedWidth == width;
                    }
                    auto& prior = seen[edge.next];
                    if (prior) {
                        value.bits.low = std::min(value.bits.low, prior->bits.low);
                        value.bits.high = std::max(value.bits.high, prior->bits.high);
                        value.aligned &= prior->aligned;
                        if (prior->bits.low == value.bits.low && prior->bits.high == value.bits.high &&
                            prior->aligned == value.aligned)
                            continue;
                    }
                    prior = value;
                    if (!queued[edge.next]) {
                        queued[edge.next] = 1;
                        queue.push_back(edge.next);
                    }
                }
            }
            if (traceWork_ > kWorkBudget)
                break;
            for (const auto& out : outputNodes) {
                const auto& bound = seen[out.node];
                // A word location in a wider store has no fixed ordinal
                // on the output until a word of the same width is read.
                if (!bound || (bound->aligned && out.width != width))
                    continue;
                if (bound->aligned || bound->bits.width() < width)
                    deps.windows[out.name].emplace(bit, *bound);
            }
        }
    }

    // Walk from an output through local copies to its input port.
    auto findCopy = [&](uint32_t node) -> std::optional<PortDependencies::Copy> {
        BitRange bits;
        for (size_t steps = 0; steps < copies.size() && driven[node] == 1; ++steps) {
            const auto copy = copies.find(node);
            if (copy == copies.end() || ++portDependencyWork_ > kWorkBudget)
                break;
            const auto& slice = copy->second.bits;
            bits = steps == 0 ? slice : BitRange{bits.low + slice.low, bits.high + slice.low};
            node = copy->second.source;
            if (const auto in = inputs.find(node); in != inputs.end() && !driven[node])
                return PortDependencies::Copy{in->second, bits};
        }
        return std::nullopt;
    };
    // A resolved net may have overlapping drivers. Keep their union only
    // when every write is modeled and the union covers the entire net.
    std::erase_if(slices, [&](const auto& entry) {
        const auto& [node, parts] = entry;
        if (external[node] || parts.writes.empty() || parts.writes.size() + parts.mergedWrites != driven[node])
            return true;
        auto writes = parts.writes;
        std::ranges::sort(writes, {}, &BitRange::low);
        int64_t end = 0;
        for (const auto& write : writes) {
            if (write.low > end)
                return true;
            end = std::max(end, write.high + 1);
        }
        return end != parts.width;
    });
    auto project = [&](uint32_t node, std::vector<PortDependencies::Route>& routes) {
        const auto start = slices.find(node);
        if (start == slices.end())
            return false;
        const BitRange full{0, start->second.width - 1};
        struct Step {
            Segment segment;
            size_t depth;
        };
        std::vector<Step> pending{{{node, full, full}, 0}};
        // Bail out on cycles and expensive reconvergence without publishing
        // a partial result. Each segment preserves ordinal bit distance.
        size_t budget = 65536;
        while (!pending.empty()) {
            const auto [step, depth] = pending.back();
            pending.pop_back();
            if (const auto in = inputs.find(step.source); in != inputs.end() && !driven[step.source]) {
                routes.push_back({deps.inputBit.at(in->second), step.input, step.output});
                continue;
            }
            const auto it = slices.find(step.source);
            if (it == slices.end() || depth >= slices.size() || it->second.segments.size() > budget)
                return false;
            budget -= it->second.segments.size();
            traceWork_ += it->second.segments.size();
            if (traceWork_ > kWorkBudget)
                return false;
            for (const auto& next : it->second.segments) {
                const auto lo = std::max(step.input.low, next.output.low);
                const auto hi = std::min(step.input.high, next.output.high);
                if (lo > hi)
                    continue;
                const auto from = next.input.low + lo - next.output.low;
                const auto to = step.output.low + lo - step.input.low;
                pending.push_back({{next.source, {from, from + hi - lo}, {to, to + hi - lo}}, depth + 1});
            }
        }
        return true;
    };
    for (auto& [name, node, width] : outputNodes) {
        if (sets[node].empty())
            sets[node].assign(words, 0); // driven by constants only
        if (!(sets[node][0] & 1)) {
            if (const auto copy = findCopy(node))
                deps.copies.emplace(name, *copy);
            else if (recordTrace_) {
                std::vector<PortDependencies::Route> routes;
                if (project(node, routes))
                    deps.routes.emplace(name, std::move(routes));
            }
            deps.outputs.emplace(std::move(name), sets[node]);
        }
    }
    auto& stored = graph_.portDependencies[instPath] = std::move(deps);
    portSummaries_[&inst] = &stored;
}

} // namespace connect
