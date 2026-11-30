#include "lint/LintRules.h"

#include "ContinuousAssignment.h"

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/Expression.h>
#include <slang/ast/Statement.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/CallExpression.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/LiteralExpressions.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/expressions/SelectExpressions.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/LoopStatements.h>
#include <slang/ast/statements/MiscStatements.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/ParameterSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <slang/ast/types/AllTypes.h>
#include <slang/syntax/AllSyntax.h>

#include <fmt/core.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <functional>
#include <optional>
#include <set>
#include <unordered_map>

namespace connect {

namespace {

using namespace slang::ast;
using slang::logic_t;
using slang::SVInt;
using slang::syntax::SyntaxKind;
using EK = ExpressionKind;
using BO = BinaryOperator;

// Interval values are kept well inside int64 so sums and products of two
// bounded operands cannot overflow.
constexpr int64_t kIntervalLimit = int64_t(1) << 40;
constexpr uint32_t kMaxIntervalWidth = 40;

const Expression& stripImplicit(const Expression& expr) {
    const Expression* current = &expr;
    while (current->kind == EK::Conversion && current->as<ConversionExpression>().isImplicit())
        current = &current->as<ConversionExpression>().operand();
    return *current;
}

// True when every name the expression reads is elaboration-time constant.
bool onlyConstantNames(const Expression& expr) {
    bool constant = true;
    auto visitor = makeVisitor(
        [&](auto&, const NamedValueExpression& named) {
            const auto kind = named.symbol.kind;
            if (kind != SymbolKind::Parameter && kind != SymbolKind::EnumValue && kind != SymbolKind::Specparam)
                constant = false;
        },
        [&](auto&, const HierarchicalValueExpression&) { constant = false; },
        [&](auto& self, const CallExpression& call) {
            if (call.isSystemCall())
                self.visitDefault(call);
            else
                constant = false;
        });
    expr.visit(visitor);
    return constant;
}

// slang only folds some constant subexpressions while binding (a shift
// amount, for instance, stays unfolded), so constant-looking expressions
// are folded on demand and memoized for the life of one lint run.
struct ConstantFolder {
    const Symbol* root = nullptr;
    std::unordered_map<const Expression*, slang::ConstantValue> cache;
};
ConstantFolder* gFolder = nullptr;

const slang::ConstantValue* constantOf(const Expression& expr) {
    const auto* constant = expr.getConstant();
    if (constant && *constant)
        return constant;
    if (!gFolder || !gFolder->root)
        return nullptr;
    auto [it, inserted] = gFolder->cache.try_emplace(&expr);
    if (inserted && onlyConstantNames(expr)) {
        EvalContext context(*gFolder->root);
        it->second = expr.eval(context);
    }
    return it->second ? &it->second : nullptr;
}

bool isConstant(const Expression& expr) {
    return constantOf(expr) != nullptr;
}

std::optional<int64_t> knownInt(const Expression& expr) {
    const auto* constant = constantOf(expr);
    if (!constant || !constant->isInteger() || constant->integer().hasUnknown())
        return std::nullopt;
    const auto& value = constant->integer();
    if (value.isSigned() && value.isNegative()) {
        auto result = value.as<int64_t>();
        if (result && *result > -kIntervalLimit)
            return result;
        return std::nullopt;
    }
    if (value.getActiveBits() > kMaxIntervalWidth)
        return std::nullopt;
    return value.as<int64_t>();
}

uint32_t integralWidth(const Expression& expr) {
    return expr.type && expr.type->isIntegral() ? expr.type->getBitWidth() : 0;
}

bool isHardwareVector(const Expression& expr) {
    return expr.type && expr.type->isIntegral() && !expr.type->isPredefinedInteger() && expr.type->getBitWidth() > 0;
}

// True when the expression names any value (parameter, genvar, signal):
// such constants come from configuration, not from a literal typo.
bool namesValue(const Expression& expr) {
    bool found = false;
    auto visitor = makeVisitor([&](auto&, const NamedValueExpression&) { found = true; },
                               [&](auto&, const HierarchicalValueExpression&) { found = true; });
    expr.visit(visitor);
    return found;
}

// True when every value the expression names is a body localparam whose
// initializer is itself literal-only: a hard-coded constant that no
// parameter override can change (unlike `localparam X = P * 2`).
bool namesOnlyFixedLocalparams(const Expression& expr, int depth = 0) {
    bool fixed = true;
    auto visitor = makeVisitor(
        [&](auto&, const NamedValueExpression& named) {
            if (named.symbol.kind != SymbolKind::Parameter) {
                fixed = false;
                return;
            }
            const auto& param = named.symbol.as<ParameterSymbol>();
            const auto* init = param.getDeclaredType()->getInitializer();
            if (!param.isLocalParam() || param.isPortParam() || !init || depth > 8 ||
                (namesValue(*init) && !namesOnlyFixedLocalparams(*init, depth + 1)))
                fixed = false;
        },
        [&](auto&, const HierarchicalValueExpression&) { fixed = false; });
    expr.visit(visitor);
    return fixed;
}

bool isComparison(BO op) {
    switch (op) {
    case BO::Equality:
    case BO::Inequality:
    case BO::CaseEquality:
    case BO::CaseInequality:
    case BO::GreaterThanEqual:
    case BO::GreaterThan:
    case BO::LessThanEqual:
    case BO::LessThan:
        return true;
    default:
        return false;
    }
}

bool isLeftShift(BO op) {
    return op == BO::LogicalShiftLeft || op == BO::ArithmeticShiftLeft;
}

bool isShift(BO op) {
    return isLeftShift(op) || op == BO::LogicalShiftRight || op == BO::ArithmeticShiftRight;
}

// Width of the value an operand actually carries: leading constant-zero
// concatenation operands (`{2'b0, a}`) are explicit headroom, not data.
uint32_t effectiveWidth(const Expression& expr) {
    const auto& inner = stripImplicit(expr);
    // A widening size cast (`20'(x)`) of an unsigned value adds zero headroom.
    if (inner.kind == EK::Conversion) {
        const auto& operand = inner.as<ConversionExpression>().operand();
        if (operand.type && operand.type->isIntegral() && !operand.type->isSigned() &&
            integralWidth(operand) <= integralWidth(inner))
            return effectiveWidth(operand);
    }
    // A non-negative constant needs only its significant bits; a mux of
    // values needs only its widest arm (`pc + (c ? 2 : 4)` is an increment).
    if (const auto value = knownInt(inner); value && *value >= 0)
        return std::max<uint32_t>(1, static_cast<uint32_t>(std::bit_width(static_cast<uint64_t>(*value))));
    if (inner.kind == EK::ConditionalOp) {
        const auto& mux = inner.as<ConditionalExpression>();
        return std::max(effectiveWidth(mux.left()), effectiveWidth(mux.right()));
    }
    uint32_t width = integralWidth(inner);
    if (inner.kind == EK::Concatenation) {
        for (const auto* operand : inner.as<ConcatenationExpression>().operands()) {
            const auto value = knownInt(*operand);
            if (!value || *value != 0)
                break;
            width -= std::min(width, integralWidth(*operand));
        }
    }
    return width;
}

// The symbol an lvalue/rvalue reference is rooted at, if any.
const ValueSymbol* rootSymbol(const Expression& expr) {
    const auto& inner = stripImplicit(expr);
    switch (inner.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
        return &inner.as<ValueExpressionBase>().symbol;
    case EK::ElementSelect:
        return rootSymbol(inner.as<ElementSelectExpression>().value());
    case EK::RangeSelect:
        return rootSymbol(inner.as<RangeSelectExpression>().value());
    case EK::MemberAccess:
        return rootSymbol(inner.as<MemberAccessExpression>().value());
    default:
        return nullptr;
    }
}

std::string rootName(const Expression& expr) {
    const auto* symbol = rootSymbol(expr);
    return symbol ? std::string(symbol->name) : std::string();
}

bool readsSymbol(const Expression& expr, const ValueSymbol& symbol) {
    bool found = false;
    auto visitor = makeVisitor([&](auto&, const NamedValueExpression& named) {
        if (&named.symbol == &symbol)
            found = true;
    });
    expr.visit(visitor);
    return found;
}

const char* opText(BO op) {
    switch (op) {
    case BO::Equality:
        return "==";
    case BO::Inequality:
        return "!=";
    case BO::CaseEquality:
        return "===";
    case BO::CaseInequality:
        return "!==";
    case BO::GreaterThanEqual:
        return ">=";
    case BO::GreaterThan:
        return ">";
    case BO::LessThanEqual:
        return "<=";
    case BO::LessThan:
        return "<";
    case BO::BinaryAnd:
        return "&";
    case BO::BinaryOr:
        return "|";
    case BO::BinaryXor:
        return "^";
    case BO::BinaryXnor:
        return "~^";
    default:
        return "?";
    }
}

bool hasXBit(const SVInt& value) {
    if (!value.hasUnknown())
        return false;
    for (uint32_t i = 0; i < value.getBitWidth(); ++i) {
        const logic_t bit = value[static_cast<int32_t>(i)];
        if (bit.value == logic_t::x.value)
            return true;
    }
    return false;
}

struct Interval {
    int64_t lo = 0;
    int64_t hi = 0;
    // Set when `hi` is clamped from an input port wider than the modeled
    // limit; the true upper bound is 2^wideBits - 1.
    uint32_t wideBits = 0;
};

std::string upperText(const Interval& bounds, int64_t offset = 0) {
    if (!bounds.wideBits)
        return std::to_string(bounds.hi + offset);
    return offset ? fmt::format("2^{}+{}", bounds.wideBits, offset - 1) : fmt::format("2^{}-1", bounds.wideBits);
}

class ExpressionLinter : public ASTVisitor<ExpressionLinter, true, true> {
public:
    std::vector<Issue> issues;

    ExpressionLinter() : previous_(gFolder) { gFolder = &folder_; }
    ~ExpressionLinter() { gFolder = previous_; }
    ExpressionLinter(const ExpressionLinter&) = delete;
    ExpressionLinter& operator=(const ExpressionLinter&) = delete;

    void handle(const InstanceSymbol& instance) {
        const std::string saved = path_;
        path_ = instance.getHierarchicalPath();
        const Symbol* savedRoot = folder_.root;
        folder_.root = &instance.body;
        scanConstantDrivers(instance.body);
        visitDefault(instance);
        folder_.root = savedRoot;
        path_ = saved;
    }

    void handle(const GenerateBlockSymbol& block) {
        if (!block.isUninstantiated)
            visitDefault(block);
    }

    // Verification-only constructs are not hardware data paths.
    void handle(const ConcurrentAssertionStatement&) {}
    void handle(const ImmediateAssertionStatement&) {}
    void handle(const PropertySymbol&) {}
    void handle(const SequenceSymbol&) {}
    void handle(const ProceduralBlockSymbol& block) {
        if (block.procedureKind != ProceduralBlockKind::Final)
            visitDefault(block);
    }

    void handle(const ParameterSymbol& param) {
        checkParameter(param);
        visitDefault(param);
    }

    void handle(const NetSymbol& net) {
        if (const auto* assignment = assignments_(net))
            checkAssignment(*assignment);
        visitDefault(net);
    }

    void handle(const AssignmentExpression& assignment) {
        checkAssignment(assignment);
        visitDefault(assignment);
    }

    void handle(const ConditionalStatement& stmt) {
        for (const auto& condition : stmt.conditions) {
            if (!condition.pattern)
                checkCondition(*condition.expr, "if condition");
        }
        if (stmt.conditions.size() == 1 && !stmt.conditions.front().pattern) {
            const auto& cond = *stmt.conditions.front().expr;
            if (const auto* value = constantOf(cond)) {
                // Only the live branch is hardware; the other is dead code.
                cond.visit(*this);
                if (value->isTrue())
                    stmt.ifTrue.visit(*this);
                else if (stmt.ifFalse)
                    stmt.ifFalse->visit(*this);
                return;
            }
        }
        for (const auto& condition : stmt.conditions)
            condition.expr->visit(*this);
        const size_t mark = guards_.size();
        for (const auto& condition : stmt.conditions)
            collectGuards(*condition.expr, true);
        stmt.ifTrue.visit(*this);
        guards_.resize(mark);
        if (stmt.ifFalse) {
            // The else branch runs only when a single condition is false.
            if (stmt.conditions.size() == 1 && !stmt.conditions.front().pattern)
                collectGuards(*stmt.conditions.front().expr, false);
            stmt.ifFalse->visit(*this);
            guards_.resize(mark);
        }
    }

    void handle(const ConditionalExpression& expr) {
        checkNestedTernary(expr);
        for (const auto& condition : expr.conditions) {
            if (!condition.pattern)
                checkCondition(*condition.expr, "conditional operator condition");
        }
        if (expr.conditions.size() == 1 && !expr.conditions.front().pattern) {
            const auto& cond = *expr.conditions.front().expr;
            if (const auto* value = constantOf(cond)) {
                cond.visit(*this);
                (value->isTrue() ? expr.left() : expr.right()).visit(*this);
                return;
            }
        }
        for (const auto& condition : expr.conditions)
            condition.expr->visit(*this);
        const size_t mark = guards_.size();
        for (const auto& condition : expr.conditions)
            collectGuards(*condition.expr, true);
        expr.left().visit(*this);
        guards_.resize(mark);
        if (expr.conditions.size() == 1 && !expr.conditions.front().pattern)
            collectGuards(*expr.conditions.front().expr, false);
        expr.right().visit(*this);
        guards_.resize(mark);
    }

    void handle(const CaseStatement& stmt) {
        checkCase(stmt);
        if (stmt.condition == CaseStatementCondition::Normal) {
            if (const auto* selector = constantOf(stmt.expr)) {
                // Visit only the branch a constant selector takes.
                const Statement* taken = stmt.defaultCase;
                for (const auto& item : stmt.items) {
                    for (const auto* label : item.expressions) {
                        const auto* value = constantOf(*label);
                        if (!value) {
                            visitDefault(stmt);
                            return;
                        }
                        if (taken == stmt.defaultCase && *value == *selector)
                            taken = item.stmt;
                    }
                }
                stmt.expr.visit(*this);
                if (taken)
                    visitCaseBody(*taken, taken == stmt.defaultCase);
                return;
            }
        }
        stmt.expr.visit(*this);
        // Under `case (sel)` / `case (sel) inside`, an item runs only when the
        // selector matches one of its labels, which bounds the selector.
        const bool narrows =
            stmt.condition == CaseStatementCondition::Normal || stmt.condition == CaseStatementCondition::Inside;
        const auto& selector = stripAllConversions(stmt.expr);
        for (const auto& item : stmt.items) {
            bool known = !item.expressions.empty();
            int64_t bound = 0;
            for (const auto* label : item.expressions) {
                label->visit(*this);
                const auto upper = label->kind == EK::ValueRange ? knownInt(label->as<ValueRangeExpression>().right())
                                                                 : knownInt(*label);
                known = known && upper;
                if (upper)
                    bound = std::max(bound, *upper);
            }
            const size_t mark = guards_.size();
            if (narrows && known && selector.kind == EK::NamedValue)
                guards_.emplace_back(&selector.as<NamedValueExpression>().symbol, bound);
            visitCaseBody(*item.stmt, false);
            guards_.resize(mark);
        }
        if (stmt.defaultCase)
            visitCaseBody(*stmt.defaultCase, true);
    }

    void handle(const WhileLoopStatement& stmt) {
        checkLoopCondition(stmt.cond);
        visitDefault(stmt);
    }

    void handle(const DoWhileLoopStatement& stmt) {
        checkLoopCondition(stmt.cond);
        visitDefault(stmt);
    }

    void handle(const ForLoopStatement& stmt) {
        if (stmt.stopExpr)
            checkLoopCondition(*stmt.stopExpr);
        visitDefault(stmt);
    }

    void handle(const BinaryExpression& expr) {
        if (isComparison(expr.op)) {
            checkCompareWidth(expr);
            checkConstantCompare(expr);
        } else if (isShift(expr.op)) {
            checkShiftAmount(expr);
        }
        visitDefault(expr);
    }

    void handle(const ElementSelectExpression& expr) {
        checkElementSelect(expr);
        visitDefault(expr);
    }

    void handle(const RangeSelectExpression& expr) {
        checkRangeSelect(expr);
        visitDefault(expr);
    }

    void handle(const IntegerLiteral& literal) {
        checkLiteralDigits(literal);
        visitDefault(literal);
    }

private:
    ConstantFolder folder_;
    ConstantFolder* previous_;
    std::string path_;
    std::set<std::tuple<std::string, uint32_t, uint64_t, std::string>> reported_;
    std::unordered_map<const ValueSymbol*, int64_t> constantDrivers_;
    svlens::ContinuousAssignmentCache assignments_;
    // Inclusive upper bounds `sym < N` / `sym <= N` proven by enclosing
    // conditions on the branch being visited.
    std::vector<std::pair<const ValueSymbol*, int64_t>> guards_;
    // True while visiting the default item of a case statement.
    bool inCaseDefault_ = false;

    void visitCaseBody(const Statement& body, bool isDefault) {
        const bool saved = inCaseDefault_;
        inCaseDefault_ = isDefault;
        body.visit(*this);
        inCaseDefault_ = saved;
    }

    static const Expression& stripAllConversions(const Expression& expr) {
        const Expression* current = &expr;
        while (current->kind == EK::Conversion)
            current = &current->as<ConversionExpression>().operand();
        return *current;
    }

    // Records the inclusive upper bounds that `cond` evaluating to `truth`
    // proves for unsigned named values (`i < N`, `!(i > N)`, else of `i >= N`).
    void collectGuards(const Expression& cond, bool truth) {
        const auto& inner = stripAllConversions(cond);
        if (inner.kind == EK::UnaryOp) {
            const auto& unary = inner.as<UnaryExpression>();
            if (unary.op == UnaryOperator::LogicalNot)
                collectGuards(unary.operand(), !truth);
            return;
        }
        if (inner.kind != EK::BinaryOp)
            return;
        const auto& binary = inner.as<BinaryExpression>();
        if ((binary.op == BO::LogicalAnd && truth) || (binary.op == BO::LogicalOr && !truth)) {
            collectGuards(binary.left(), truth);
            collectGuards(binary.right(), truth);
            return;
        }
        const auto& left = stripAllConversions(binary.left());
        const auto& right = stripAllConversions(binary.right());
        const Expression* named = nullptr;
        std::optional<int64_t> c;
        BO op = binary.op;
        if (left.kind == EK::NamedValue) {
            named = &left;
            c = knownInt(binary.right());
        } else if (right.kind == EK::NamedValue) {
            // Mirror `N op sym` into `sym op' N`.
            named = &right;
            c = knownInt(binary.left());
            switch (op) {
            case BO::LessThan:
                op = BO::GreaterThan;
                break;
            case BO::LessThanEqual:
                op = BO::GreaterThanEqual;
                break;
            case BO::GreaterThan:
                op = BO::LessThan;
                break;
            case BO::GreaterThanEqual:
                op = BO::LessThanEqual;
                break;
            default:
                break;
            }
        }
        if (!named || !c)
            return;
        if (!truth) {
            switch (op) {
            case BO::LessThan:
                op = BO::GreaterThanEqual;
                break;
            case BO::LessThanEqual:
                op = BO::GreaterThan;
                break;
            case BO::GreaterThan:
                op = BO::LessThanEqual;
                break;
            case BO::GreaterThanEqual:
                op = BO::LessThan;
                break;
            default:
                return;
            }
        }
        const auto& symbol = named->as<NamedValueExpression>().symbol;
        if (op == BO::LessThan)
            guards_.emplace_back(&symbol, *c - 1);
        else if (op == BO::LessThanEqual || (op == BO::Equality && truth))
            guards_.emplace_back(&symbol, *c);
    }

    void report(const std::string& rule, const std::string& name, slang::SourceLocation location, std::string detail) {
        const uint32_t buffer = location.valid() ? location.buffer().getId() : 0;
        const uint64_t offset = location.valid() ? location.offset() : 0;
        // Instances that differ only in path are reported once; a different
        // parameterization that changes the finding is reported separately.
        if (!reported_.emplace(rule, buffer, offset, detail).second)
            return;
        issues.push_back(makeLintIssue(rule, path_, name, location, std::move(detail)));
    }

    // Records nets/variables whose only driver is one continuous assignment
    // of a constant to the whole symbol (`assign k = 4'd9;`).
    void scanConstantDrivers(const Scope& scope) {
        std::unordered_map<const ValueSymbol*, int> drives;
        std::unordered_map<const ValueSymbol*, int64_t> values;
        std::function<void(const Scope&)> scan = [&](const Scope& current) {
            for (const auto& member : current.members()) {
                if (const auto* assignment = assignments_(member)) {
                    const auto& lhs = stripImplicit(assignment->left());
                    if (lhs.kind != EK::NamedValue)
                        continue;
                    const auto& symbol = lhs.as<NamedValueExpression>().symbol;
                    ++drives[&symbol];
                    if (auto value = knownInt(assignment->right()))
                        values[&symbol] = *value;
                } else if (member.kind == SymbolKind::GenerateBlock &&
                           !member.as<GenerateBlockSymbol>().isUninstantiated) {
                    scan(member.as<GenerateBlockSymbol>());
                }
            }
        };
        scan(scope);
        for (const auto& [symbol, value] : values) {
            if (drives[symbol] == 1)
                constantDrivers_[symbol] = value;
        }
    }

    static bool isInputPort(const ValueSymbol& symbol) {
        for (auto* ref = symbol.getFirstPortBackref(); ref; ref = ref->getNextBackreference()) {
            if (ref->port && ref->port->direction == ArgumentDirection::In)
                return true;
        }
        return false;
    }

    // Value range of an index expression whose leaves the module cannot
    // constrain: constants, constant-driven nets, and input ports.
    std::optional<Interval> interval(const Expression& expr) const {
        if (auto value = knownInt(expr))
            return Interval{*value, *value};
        const uint32_t width = integralWidth(expr);
        if (expr.kind == EK::Conversion) {
            const auto& conversion = expr.as<ConversionExpression>();
            const auto inner = interval(conversion.operand());
            if (!inner || !conversion.isImplicit() || !conversion.operand().type ||
                conversion.operand().type->isSigned() || width < integralWidth(conversion.operand()))
                return std::nullopt;
            return inner;
        }
        if (!expr.type || !expr.type->isIntegral() || width == 0)
            return std::nullopt;
        if (expr.kind == EK::NamedValue) {
            const auto& symbol = expr.as<NamedValueExpression>().symbol;
            if (auto it = constantDrivers_.find(&symbol); it != constantDrivers_.end())
                return Interval{it->second, it->second};
            if (!isInputPort(symbol) || expr.type->isSigned())
                return std::nullopt;
            Interval result{0, (int64_t(1) << std::min(width, kMaxIntervalWidth)) - 1};
            if (width > kMaxIntervalWidth)
                result.wideBits = width;
            for (const auto& [guarded, bound] : guards_) {
                if (guarded == &symbol && bound < result.hi) {
                    result.hi = bound;
                    result.wideBits = 0;
                }
            }
            if (result.hi < result.lo)
                return std::nullopt;
            return result;
        }
        if (expr.kind != EK::BinaryOp)
            return std::nullopt;
        const auto& binary = expr.as<BinaryExpression>();
        const auto left = interval(binary.left());
        const auto right = interval(binary.right());
        if (!left || !right || left->wideBits || right->wideBits)
            return std::nullopt;
        Interval result;
        switch (binary.op) {
        case BO::Add:
            result = {left->lo + right->lo, left->hi + right->hi};
            break;
        case BO::Subtract:
            result = {left->lo - right->hi, left->hi - right->lo};
            break;
        case BO::Multiply: {
            const int64_t products[] = {left->lo * right->lo, left->lo * right->hi, left->hi * right->lo,
                                        left->hi * right->hi};
            result = {*std::min_element(std::begin(products), std::end(products)),
                      *std::max_element(std::begin(products), std::end(products))};
            break;
        }
        case BO::LogicalShiftLeft:
            if (right->lo != right->hi || right->lo < 0 || right->lo > 20)
                return std::nullopt;
            result = {left->lo << right->lo, left->hi << right->lo};
            break;
        default:
            return std::nullopt;
        }
        // Results that wrap in the expression's own width are not modeled.
        if (result.lo < 0 || result.hi >= kIntervalLimit || (width < 63 && result.hi >= (int64_t(1) << width)))
            return std::nullopt;
        return result;
    }

    void checkAssignment(const AssignmentExpression& assignment) {
        const auto& lhs = assignment.left();
        if (!isHardwareVector(lhs))
            return;
        const uint32_t target = lhs.type->getBitWidth();
        const auto& rhs = stripImplicit(assignment.right());
        checkXAssignment(assignment.right(), rootName(lhs), rhs.sourceRange.start());

        if (assignment.isCompound())
            return;
        if (rhs.kind == EK::IntegerLiteral) {
            const auto& literal = rhs.as<IntegerLiteral>();
            const SVInt value = literal.getValue();
            if (!literal.isDeclaredUnsized && value.getBitWidth() < target && !value.hasUnknown() && value != 0) {
                report(
                    "literal-zero-extended", rootName(lhs), rhs.sourceRange.start(),
                    fmt::format("{}-bit literal is zero-extended to the {}-bit target", value.getBitWidth(), target));
            }
            return;
        }
        if (rhs.kind != EK::BinaryOp)
            return;
        const auto& binary = rhs.as<BinaryExpression>();
        const auto& left = stripImplicit(binary.left());
        const auto& right = stripImplicit(binary.right());
        // Only a full-width add of two full-width operands is flagged: adding
        // a narrower increment or offset, or accumulating into the target
        // itself, is the modular counter/pointer idiom.
        const auto* target_symbol = rootSymbol(lhs);
        if (binary.op == BO::Add && !isConstant(left) && !isConstant(right) && isHardwareVector(left) &&
            isHardwareVector(right) && !(target_symbol && readsSymbol(rhs, *target_symbol))) {
            const uint32_t narrow = std::min(effectiveWidth(left), effectiveWidth(right));
            if (narrow >= target) {
                report("carry-loss", rootName(lhs), binary.sourceRange.start(),
                       fmt::format("{}-bit sum of two {}-bit operands is stored in {} bits; the carry-out is lost",
                                   narrow + 1, narrow, target));
            }
        }
        // `sr <= sr << 1` is a shift register: dropping the MSB is the point.
        if (isLeftShift(binary.op) && !isConstant(left) && isHardwareVector(left) &&
            !(target_symbol && readsSymbol(rhs, *target_symbol))) {
            const auto amount = knownInt(binary.right());
            const uint32_t width = effectiveWidth(left);
            if (amount && *amount > 0 && *amount < 1024 && width + *amount > target) {
                report("shift-overflow", rootName(lhs), binary.sourceRange.start(),
                       fmt::format("{}-bit value shifted left by {} needs {} bits but the target holds {}; the "
                                   "shifted-out MSBs are lost",
                                   width, *amount, width + *amount, target));
            }
        }
    }

    static bool isAllX(const SVInt& value) {
        for (uint32_t i = 0; i < value.getBitWidth(); ++i) {
            if (value[static_cast<int32_t>(i)].value != logic_t::x.value)
                return false;
        }
        return value.getBitWidth() > 0;
    }

    // X literals inside a data expression (comparison operands are checks,
    // not data, and are ignored). An all-X fill in a case default is the
    // synthesis don't-care idiom and is not flagged.
    void checkXAssignment(const Expression& rhs, const std::string& name, slang::SourceLocation location) {
        if (inCaseDefault_) {
            const auto& value = stripImplicit(rhs);
            if ((value.kind == EK::UnbasedUnsizedIntegerLiteral &&
                 isAllX(value.as<UnbasedUnsizedIntegerLiteral>().getValue())) ||
                (value.kind == EK::IntegerLiteral && isAllX(value.as<IntegerLiteral>().getValue())))
                return;
        }
        bool data = false;
        bool amount = false;
        struct XFinder : public ASTVisitor<XFinder, false, true> {
            bool* found;
            bool* amount;
            void handle(const BinaryExpression& expr) {
                if (isComparison(expr.op) || expr.op == BO::WildcardEquality || expr.op == BO::WildcardInequality)
                    return;
                if (isShift(expr.op)) {
                    expr.left().visit(*this);
                    bool* saved = found;
                    found = amount;
                    expr.right().visit(*this);
                    found = saved;
                    return;
                }
                visitDefault(expr);
            }
            void handle(const InsideExpression&) {}
            void handle(const IntegerLiteral& literal) {
                if (hasXBit(literal.getValue()))
                    *found = true;
            }
            void handle(const UnbasedUnsizedIntegerLiteral& literal) {
                if (hasXBit(literal.getValue()))
                    *found = true;
            }
        } finder;
        finder.found = &data;
        finder.amount = &amount;
        rhs.visit(finder);
        if (data)
            report("x-assignment", name, location,
                   "X value assigned in a data expression; simulation and synthesis may disagree");
        else if (amount)
            report("x-assignment", name, location, "X value used as a shift amount; the shifted result is all X");
    }

    void checkCondition(const Expression& cond, const char* what) {
        if (isConstant(cond)) {
            if (!namesValue(cond))
                report("constant-condition", "if", cond.sourceRange.start(),
                       fmt::format("{} is a constant literal expression; one branch is dead", what));
            return;
        }
        const auto& inner = stripImplicit(cond);
        if (inner.kind != EK::BinaryOp)
            return;
        const auto& binary = inner.as<BinaryExpression>();
        switch (binary.op) {
        case BO::BinaryAnd:
        case BO::BinaryOr:
        case BO::BinaryXor:
        case BO::BinaryXnor:
            break;
        default:
            return;
        }
        // `if (a & MASK)` is a mask test; `&&` with a constant would be meaningless.
        if (binary.op == BO::BinaryAnd && (isConstant(binary.left()) || isConstant(binary.right())))
            return;
        const uint32_t width =
            std::max(integralWidth(stripImplicit(binary.left())), integralWidth(stripImplicit(binary.right())));
        if (width > 1)
            report("bitwise-in-condition", opText(binary.op), binary.sourceRange.start(),
                   fmt::format("bitwise '{}' on {}-bit vectors used as {}; a logical operator was likely "
                               "intended",
                               opText(binary.op), width, what));
    }

    // Loop conditions: a constant (`while (1)`) is an intentional loop form,
    // so only the bitwise-operator check applies.
    void checkLoopCondition(const Expression& cond) {
        if (!isConstant(cond))
            checkCondition(cond, "loop condition");
    }

    void checkNestedTernary(const ConditionalExpression& expr) {
        if (!expr.syntax || expr.syntax->kind != SyntaxKind::ConditionalExpression)
            return;
        const auto& syntax = expr.syntax->as<slang::syntax::ConditionalExpressionSyntax>();
        if (syntax.left->kind == SyntaxKind::ConditionalExpression)
            report("nested-ternary-parentheses", "?:", syntax.left->sourceRange().start(),
                   "nested conditional operator in the true branch is not parenthesized; mux grouping is "
                   "ambiguous to readers");
    }

    static bool isConstantLabel(const Expression& label) {
        if (label.kind == EK::ValueRange) {
            const auto& range = label.as<ValueRangeExpression>();
            return isConstant(range.left()) && isConstant(range.right());
        }
        return isConstant(label);
    }

    void checkCase(const CaseStatement& stmt) {
        bool allConstant = true;
        const Expression* firstVariable = nullptr;
        for (const auto& item : stmt.items) {
            for (const auto* label : item.expressions) {
                if (!isConstantLabel(*label)) {
                    allConstant = false;
                    if (!firstVariable)
                        firstVariable = label;
                }
            }
        }
        if (isConstant(stmt.expr)) {
            // A parameter selector is configuration, like `if (EN)`; a
            // localparam fixed to a literal is not (SpyGlass W226).
            if (allConstant && (!namesValue(stmt.expr) || namesOnlyFixedLocalparams(stmt.expr)))
                report("constant-case-selector", "case", stmt.expr.sourceRange.start(),
                       "case selector is a constant expression; the case always takes the same branch");
            return;
        }
        // A constant selector with variable labels is the reverse-case idiom
        // (`case (1'b1)`) and is handled above.
        if (firstVariable)
            report("non-constant-case-label", rootName(*firstVariable), firstVariable->sourceRange.start(),
                   "case item label is a non-constant expression; it synthesizes to a priority comparator "
                   "chain and overlaps are not checked");
    }

    void checkCompareWidth(const BinaryExpression& expr) {
        const auto& left = stripImplicit(expr.left());
        const auto& right = stripImplicit(expr.right());
        if (isConstant(left) || isConstant(right) || !isHardwareVector(left) || !isHardwareVector(right))
            return;
        const uint32_t lw = left.type->getBitWidth();
        const uint32_t rw = right.type->getBitWidth();
        if (lw != rw)
            report("compare-width-mismatch", opText(expr.op), expr.sourceRange.start(),
                   fmt::format("'{}' compares a {}-bit operand with a {}-bit operand", opText(expr.op), lw, rw));
    }

    void checkConstantCompare(const BinaryExpression& expr) {
        if (expr.op == BO::CaseEquality || expr.op == BO::CaseInequality)
            return;
        const auto& left = stripImplicit(expr.left());
        const auto& right = stripImplicit(expr.right());
        const bool leftConst = isConstant(left);
        const bool rightConst = isConstant(right);
        if (leftConst == rightConst)
            return;
        const auto& variable = leftConst ? right : left;
        const auto& constantSide = leftConst ? expr.left() : expr.right();
        if (!isHardwareVector(variable) || variable.type->isSigned() || namesValue(leftConst ? left : right))
            return;
        const uint32_t width = variable.type->getBitWidth();
        const auto* constant = constantOf(constantSide);
        if (!constant || !constant->isInteger() || constant->integer().hasUnknown())
            return;
        const SVInt& raw = constant->integer();
        if (raw.isSigned() && raw.isNegative())
            return;
        // Compare c with max = 2^width - 1 through its bit pattern, so any
        // width works.
        const uint32_t active = raw.getActiveBits();
        const bool isZero = active == 0;
        const bool aboveMax = active > width;
        const bool atOrAboveMax = aboveMax || (active == width && raw.countOnes() == width);
        // Normalize to `variable OP c`.
        BO op = expr.op;
        if (leftConst) {
            switch (op) {
            case BO::GreaterThan:
                op = BO::LessThan;
                break;
            case BO::GreaterThanEqual:
                op = BO::LessThanEqual;
                break;
            case BO::LessThan:
                op = BO::GreaterThan;
                break;
            case BO::LessThanEqual:
                op = BO::GreaterThanEqual;
                break;
            default:
                break;
            }
        }
        std::optional<bool> result;
        switch (op) {
        case BO::GreaterThan:
            if (atOrAboveMax)
                result = false;
            break;
        case BO::GreaterThanEqual:
            if (isZero)
                result = true;
            else if (aboveMax)
                result = false;
            break;
        case BO::LessThan:
            if (isZero)
                result = false;
            else if (aboveMax)
                result = true;
            break;
        case BO::LessThanEqual:
            if (atOrAboveMax)
                result = true;
            break;
        case BO::Equality:
            if (aboveMax)
                result = false;
            break;
        case BO::Inequality:
            if (aboveMax)
                result = true;
            break;
        default:
            break;
        }
        if (result) {
            const std::string max =
                width < 64 ? std::to_string((uint64_t(1) << width) - 1) : fmt::format("2^{}-1", width);
            report("constant-comparison", opText(expr.op), expr.sourceRange.start(),
                   fmt::format("unsigned {}-bit value (range 0..{}) compared with constant {}: the result is always "
                               "{}",
                               width, max, raw.toString(slang::LiteralBase::Decimal, false),
                               *result ? "true" : "false"));
        }
    }

    void checkShiftAmount(const BinaryExpression& expr) {
        const auto& value = stripImplicit(expr.left());
        if (isConstant(value) || !isHardwareVector(value) || !expr.type || !expr.type->isIntegral())
            return;
        // A parameter-derived amount only degenerates for some configurations.
        if (namesValue(expr.right()))
            return;
        const auto* constant = constantOf(expr.right());
        if (!constant || !constant->isInteger() || constant->integer().hasUnknown())
            return;
        // The shift amount is always treated as unsigned (`x << -1` is huge).
        SVInt amount = constant->integer();
        amount.setSigned(false);
        const uint32_t width = expr.type->getBitWidth();
        if (amount.getActiveBits() <= 32 && *amount.as<uint64_t>() < width)
            return;
        report("shift-amount-overflow", rootName(value), expr.sourceRange.start(),
               fmt::format("constant shift amount {} is not less than the {}-bit operand width; every "
                           "data bit is shifted out",
                           amount.toString(slang::LiteralBase::Decimal, false), width));
    }

    void checkElementSelect(const ElementSelectExpression& expr) {
        const Type* valueType = expr.value().type.get();
        if (!valueType || !valueType->hasFixedRange() || isConstant(expr.selector()))
            return;
        const auto range = valueType->getFixedRange();
        const auto& selector = stripImplicit(expr.selector());
        // An explicit slice (`cnt[0]`) states the intended index width.
        const bool sliced = selector.kind == EK::ElementSelect || selector.kind == EK::RangeSelect;
        if (!sliced && isHardwareVector(selector) && !selector.type->isSigned() && range.lower() >= 0) {
            const uint32_t width = selector.type->getBitWidth();
            if (width < 32 && ((uint64_t(1) << width) - 1) < static_cast<uint64_t>(range.upper())) {
                report("index-too-narrow", rootName(expr.value()), selector.sourceRange.start(),
                       fmt::format("{}-bit index reaches 0..{} but the indexed range is [{}:{}]", width,
                                   (uint64_t(1) << width) - 1, range.left, range.right));
                return;
            }
        }
        const auto bounds = interval(expr.selector());
        if (bounds && (bounds->hi > range.upper() || bounds->lo < range.lower()))
            report("index-out-of-range", rootName(expr.value()), expr.selector().sourceRange.start(),
                   fmt::format("index can take values {}..{} outside the indexed range [{}:{}]", bounds->lo,
                               upperText(*bounds), range.left, range.right));
    }

    void checkRangeSelect(const RangeSelectExpression& expr) {
        const auto kind = expr.getSelectionKind();
        if (kind == RangeSelectionKind::Simple)
            return;
        const Type* valueType = expr.value().type.get();
        if (!valueType || !valueType->hasFixedRange() || isConstant(expr.left()))
            return;
        const auto count = knownInt(expr.right());
        const auto base = interval(expr.left());
        if (!count || *count <= 0 || !base)
            return;
        const auto range = valueType->getFixedRange();
        const int64_t lo = kind == RangeSelectionKind::IndexedUp ? base->lo : base->lo - *count + 1;
        const int64_t hi = kind == RangeSelectionKind::IndexedUp ? base->hi + *count - 1 : base->hi;
        if (hi > range.upper() || lo < range.lower())
            report("part-select-out-of-range", rootName(expr.value()), expr.left().sourceRange.start(),
                   fmt::format("indexed part-select can address bits {}..{} outside the range [{}:{}]", lo,
                               kind == RangeSelectionKind::IndexedUp ? upperText(*base, *count - 1) : upperText(*base),
                               range.left, range.right));
    }

    void checkLiteralDigits(const IntegerLiteral& literal) {
        if (literal.isDeclaredUnsized || !literal.syntax || literal.syntax->kind != SyntaxKind::IntegerVectorExpression)
            return;
        const auto& syntax = literal.syntax->as<slang::syntax::IntegerVectorExpressionSyntax>();
        const auto baseText = syntax.base.rawText();
        if (baseText.empty())
            return;
        const char base = static_cast<char>(std::tolower(static_cast<unsigned char>(baseText.back())));
        const uint32_t bitsPerDigit = base == 'b' ? 1 : base == 'o' ? 3 : base == 'h' ? 4 : 0;
        if (!bitsPerDigit)
            return;
        std::string digits;
        for (const char ch : syntax.value.rawText()) {
            if (ch != '_')
                digits += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        const uint32_t size = literal.getValue().getBitWidth();
        if (digits.size() < 2 || digits.size() * bitsPerDigit >= size)
            return;
        const auto text = fmt::format("{}{}{}", syntax.size.rawText(), baseText, syntax.value.rawText());
        if (digits.front() == 'x')
            report("literal-x-extended", text, literal.sourceRange.start(),
                   fmt::format("{} has fewer digits than its {}-bit size; the leading x is extended into the "
                               "upper bits",
                               text, size));
        else if (digits.front() == 'z' || digits.front() == '?')
            report("literal-z-extended", text, literal.sourceRange.start(),
                   fmt::format("{} has fewer digits than its {}-bit size; the leading z is extended into the "
                               "upper bits",
                               text, size));
        else if (base == 'b')
            report("undersized-binary-literal", text, literal.sourceRange.start(),
                   fmt::format("{} has {} binary digits for a {}-bit size; a digit may be missing", text, digits.size(),
                               size));
    }

    void checkParameter(const ParameterSymbol& param) {
        if (param.isFromGenvar() || param.isFromConfig())
            return;
        const auto* syntax = param.getSyntax();
        if (syntax && syntax->parent && syntax->parent->kind == SyntaxKind::ParameterDeclaration) {
            const auto& decl = syntax->parent->as<slang::syntax::ParameterDeclarationSyntax>();
            if (decl.type->kind == SyntaxKind::ImplicitType) {
                const auto& implicit = decl.type->as<slang::syntax::ImplicitTypeSyntax>();
                const auto& value = param.getValue();
                if (!implicit.signing && implicit.dimensions.empty() && !value.isString() &&
                    !param.isImplicitString({}))
                    report("untyped-parameter", std::string(param.name), param.location,
                           fmt::format("{} {} has no explicit data type; its width and signedness come from "
                                       "its value",
                                       param.isLocalParam() ? "localparam" : "parameter", param.name));
            }
        }
        const auto& value = param.getValue();
        if (value.isInteger() && hasXBit(value.integer()) && param.getType().isFourState())
            report("parameter-x-value", std::string(param.name), param.location,
                   fmt::format("4-state {} {} carries X bits ({}) into the logic it configures",
                               param.isLocalParam() ? "localparam" : "parameter", param.name,
                               value.integer().toString()));
    }
};

} // namespace

std::vector<Issue> collectExpressionLintIssues(slang::ast::Compilation& compilation, const std::string& top) {
    ExpressionLinter linter;
    for (const auto* instance : compilation.getRoot().topInstances) {
        if (instance && (top.empty() || instance->name == top))
            instance->visit(linter);
    }
    return std::move(linter.issues);
}

} // namespace connect
