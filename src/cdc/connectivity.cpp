#include "instance_members.h"
#include "PackedOperands.h"
#include "slice_writers.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/ast_utils.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/LiteralExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/types/Type.h"
#include "slang/ast/types/NetType.h"
#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"
#include "slang/ast/ASTVisitor.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace sv_cdccheck {

ConnectivityBuilder::ConnectivityBuilder(slang::ast::Compilation& compilation,
                                         const std::vector<std::unique_ptr<FFNode>>& ff_nodes)
    : compilation_(compilation), ff_nodes_(ff_nodes) {}

std::unordered_map<std::string, FFNode*> ConnectivityBuilder::buildFFOutputMap() const {
    std::unordered_map<std::string, FFNode*> map;
    for (auto& ff : ff_nodes_) {
        // Multiple procedural writers may share a hierarchical path.
        map[ff->hier_path] = ff.get();
    }
    return map;
}

// ─── Bits of a signal ───
//
// Resolution follows bits where an expression names them: a reader of
// `bus[1]` is fed only by what drives bit 1 of `bus`, not by the drivers of
// its other slices.

namespace {

// Bits [lo, hi) of a value, counted from its least significant bit. hi is
// kAllBits for "up to the top" when svlens does not know the width (an
// unpacked array, a string).
constexpr int64_t kAllBits = std::numeric_limits<int64_t>::max();
// Larger arrays keep the conservative whole-array dependency to bound
// the number of candidate drivers per dynamic select.
constexpr int64_t kMaxIndexedRows = 256;

struct BitRange {
    int64_t lo = 0;
    int64_t hi = kAllBits;
    bool empty() const { return lo >= hi; }
};

BitRange intersect(const BitRange& a, const BitRange& b) {
    return {std::max(a.lo, b.lo), std::min(a.hi, b.hi)};
}

// `bits` moved up by `delta`: where a part of one value lands in another.
BitRange shifted(const BitRange& bits, int64_t delta) {
    return {bits.lo + delta, bits.hi == kAllBits ? kAllBits : bits.hi + delta};
}

int64_t widthOf(const slang::ast::Type* type) {
    return type && type->isIntegral() ? static_cast<int64_t>(type->getBitWidth()) : kAllBits;
}

int64_t widthOf(const slang::ast::Expression& expr) {
    return widthOf(expr.type);
}

// A signal read or written: a variable, net or port of an instance, or a
// hierarchical reference to a declaration in another scope, and its bits.
struct SignalBits {
    const slang::ast::ValueSymbol* symbol = nullptr;
    const slang::ast::ValueSymbol* external = nullptr;
    BitRange bits;
    bool exact = true; // false: a dynamic index or an unpacked element picks some of `bits`
    std::string name;  // collectReads only: the read's name, as referenceName gives it
    // A member of rows[i] can come from the same field of any row.
    int64_t stride = 0;
    int64_t count = 1;
    // Read in the body of a called subroutine, where its name is looked up
    // from the subroutine's declaration, not from the reader.
    bool in_body = false;

    // Contiguous full rows share one interval. Keep partial fields separate.
    void mergeWholeRows() {
        if (stride && bits.hi - bits.lo == stride) {
            bits.hi += (count - 1) * stride;
            count = 1;
        }
    }
};

// The bits of `value` that the constant select `select` of it names.
std::optional<BitRange> selectedBits(const slang::ast::Expression& select, const slang::ast::Expression& value) {
    const auto selected = selectedIndices(select, value);
    if (!selected)
        return std::nullopt;
    const auto range = value.type->getFixedRange();
    const int64_t element = value.type->isUnpackedArray() ? widthOf(value.type->getArrayElementType())
                                                          : widthOf(value) / static_cast<int64_t>(range.width());
    if (element <= 0)
        return std::nullopt;
    const int64_t low = range.translateIndex(selected->right);
    return BitRange{low * element, (low + selected->width()) * element};
}

// The signal `expr` names, through selects and packed struct members, and
// its bits; nullopt for anything else, a constant included (parameters,
// type parameters and enum values, as in collectReferencedSignals).
std::optional<SignalBits> signalBits(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue: {
        const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::TypeParameter ||
            symbol.kind == slang::ast::SymbolKind::EnumValue)
            return std::nullopt;
        SignalBits signal;
        if (expr.kind == EK::HierarchicalValue)
            signal.external = &symbol;
        else
            signal.symbol = &symbol;
        signal.bits = {0, widthOf(expr)};
        return signal;
    }
    case EK::MemberAccess: {
        const auto& access = expr.as<slang::ast::MemberAccessExpression>();
        auto signal = signalBits(access.value());
        if (!signal)
            return std::nullopt;
        // A packed struct member is a fixed part of the struct's bits.
        if (signal->exact && access.member.kind == slang::ast::SymbolKind::Field &&
            widthOf(access.value()) != kAllBits && widthOf(expr) != kAllBits) {
            const auto lo =
                signal->bits.lo + static_cast<int64_t>(access.member.as<slang::ast::FieldSymbol>().bitOffset);
            signal->bits = {lo, lo + widthOf(expr)};
        } else {
            signal->exact = false;
        }
        return signal;
    }
    case EK::ElementSelect:
    case EK::RangeSelect: {
        const auto& value = expr.kind == EK::ElementSelect ? expr.as<slang::ast::ElementSelectExpression>().value()
                                                           : expr.as<slang::ast::RangeSelectExpression>().value();
        auto signal = signalBits(value);
        if (!signal)
            return std::nullopt;
        // Use the declared row offset even across a copy. A later field
        // read must see the same bits as a direct read of that field.
        const auto part = signal->exact ? selectedBits(expr, value) : std::nullopt;
        if (part) {
            signal->bits = shifted(*part, signal->bits.lo);
        } else if (signal->exact && !signal->stride && expr.kind == EK::ElementSelect && expr.type &&
                   expr.type->isIntegral() && !expr.type->isScalar() && value.type && value.type->hasFixedRange() &&
                   value.type->getFixedRange().width() <= kMaxIndexedRows) {
            signal->count = value.type->getFixedRange().width();
            signal->stride = widthOf(expr);
            signal->bits.hi = signal->bits.lo + signal->stride;
        } else {
            signal->exact = false;
        }
        return signal;
    }
    default:
        return std::nullopt;
    }
}

// The name collectReferencedSignals gives a read: a signal's name, a
// hierarchical reference's path or a struct member's path (`pair.lo`); a
// select takes the name of what it selects from. Empty when it gives none.
std::string referenceName(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
        return std::string(expr.as<slang::ast::NamedValueExpression>().symbol.name);
    case EK::HierarchicalValue:
        return expr.as<slang::ast::HierarchicalValueExpression>().symbol.getHierarchicalPath();
    case EK::MemberAccess: {
        const auto& access = expr.as<slang::ast::MemberAccessExpression>();
        const auto inner = access.value().kind;
        if (inner != EK::NamedValue && inner != EK::HierarchicalValue && inner != EK::MemberAccess)
            return referenceName(access.value());
        auto base = referenceName(access.value());
        return base.empty() ? std::string{} : base + "." + std::string(access.member.name);
    }
    case EK::ElementSelect:
        return referenceName(expr.as<slang::ast::ElementSelectExpression>().value());
    case EK::RangeSelect:
        return referenceName(expr.as<slang::ast::RangeSelectExpression>().value());
    default:
        return {};
    }
}

void collectReads(const slang::ast::Expression& expr, std::vector<SignalBits>& reads);

// A variable index selects data through a mux. Its clock can be different
// from those of the data inputs, including for nested member selects.
void collectIndexReads(const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::MemberAccess) {
        collectIndexReads(expr.as<slang::ast::MemberAccessExpression>().value(), reads);
    } else if (expr.kind == EK::ElementSelect) {
        const auto& select = expr.as<slang::ast::ElementSelectExpression>();
        collectIndexReads(select.value(), reads);
        if (!select.selector().getConstant())
            collectReads(select.selector(), reads);
    } else if (expr.kind == EK::RangeSelect) {
        const auto& select = expr.as<slang::ast::RangeSelectExpression>();
        collectIndexReads(select.value(), reads);
        if (!select.left().getConstant())
            collectReads(select.left(), reads);
    }
}

void appendSignalReads(SignalBits signal, const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    signal.name = referenceName(expr);
    if (!signal.exact || signal.stride)
        collectIndexReads(expr, reads);
    signal.mergeWholeRows();
    for (int64_t i = 1; i < signal.count; ++i) {
        auto& copy = reads.emplace_back(signal);
        copy.bits = shifted(copy.bits, i * signal.stride);
    }
    reads.push_back(std::move(signal));
}

struct FieldCopy {
    BitRange input;
    BitRange output;
};

// Prove a packed field extractor from its writes, including code that
// reduces unused input bits into a separate local. No control flow, calls,
// partial coverage or writes to an argument are allowed in this proof.
std::vector<FieldCopy> packedProjection(const slang::ast::CallExpression& call) {
    using namespace slang::ast;
    if (call.isSystemCall() || call.arguments().size() != 1 || !call.arguments()[0])
        return {};
    const auto* fn = std::get<0>(call.subroutine);
    if (!fn || !fn->returnValVar || fn->getArguments().size() != 1 || widthOf(call) == kAllBits)
        return {};
    const auto* formal = fn->getArguments().front();
    if (formal->direction != ArgumentDirection::In || !formal->getType().isStruct() ||
        !formal->getType().isIntegral() || !formal->getType().isEquivalent(*call.arguments()[0]->type))
        return {};
    const auto& body = fn->getBody();
    const auto* list = body.as_if<StatementList>();
    if (list && list->list.empty())
        return {};
    const auto* last = list ? list->list.back() : &body;
    const auto* ret = last->as_if<ReturnStatement>();
    if (!ret || !ret->expr || widthOf(*ret->expr) != widthOf(call))
        return {};
    const auto result = signalBits(*ret->expr);
    if (!result || !result->symbol || !result->exact || result->stride)
        return {};
    const bool direct = result->symbol == formal;
    if (!direct && ret->expr->kind != ExpressionKind::NamedValue)
        return {};
    std::vector<FieldCopy> copies;
    if (direct)
        copies.push_back({result->bits, {0, widthOf(call)}});
    std::unordered_set<const ValueSymbol*> locals;
    if (list) {
        for (const auto* item : list->list) {
            if (item == last)
                break;
            if (const auto* decl = item->as_if<VariableDeclStatement>()) {
                if (decl->symbol.getInitializer() || decl->symbol.lifetime != VariableLifetime::Automatic)
                    return {};
                locals.insert(&decl->symbol);
                continue;
            }
            const auto* stmt = item->as_if<ExpressionStatement>();
            const auto* assign = stmt ? stmt->expr.as_if<AssignmentExpression>() : nullptr;
            if (!assign || assign->isNonBlocking() || assign->isCompound() || assign->timingControl)
                return {};
            const auto dst = signalBits(assign->left());
            if (!dst || !dst->exact || dst->stride || !locals.contains(dst->symbol))
                return {};
            const auto* rhs = &assign->right();
            if (dst->symbol != result->symbol) {
                if (const auto* op = rhs->as_if<UnaryExpression>(); op && op->op == UnaryOperator::BitwiseXor)
                    rhs = &op->operand();
            }
            const auto src = signalBits(*rhs);
            if (!src || !src->exact || src->stride || src->symbol != formal)
                return {};
            if (dst->symbol == result->symbol) {
                if (src->bits.hi - src->bits.lo != dst->bits.hi - dst->bits.lo)
                    return {};
                copies.push_back({src->bits, dst->bits});
            }
        }
    }
    std::ranges::sort(copies, {}, [](const FieldCopy& copy) { return copy.output.lo; });
    int64_t end = 0;
    for (const auto& copy : copies) {
        if (copy.output.lo != end)
            return {};
        end = copy.output.hi;
    }
    if (end != widthOf(call))
        return {};
    return copies;
}

bool projectCall(const slang::ast::CallExpression& call, BitRange want, const auto& emit) {
    const auto copies = packedProjection(call);
    if (copies.empty())
        return false;
    for (const auto& copy : copies) {
        const auto part = intersect(want, copy.output);
        if (!part.empty())
            emit(*call.arguments().front(), shifted(part, copy.input.lo - copy.output.lo), part);
    }
    return true;
}

// Every signal `expr` reads and the bits it names.
void collectReads(const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess:
    case EK::ElementSelect:
    case EK::RangeSelect:
        if (auto signal = signalBits(expr)) {
            appendSignalReads(std::move(*signal), expr, reads);
        } else if (expr.kind == EK::MemberAccess)
            collectReads(expr.as<slang::ast::MemberAccessExpression>().value(), reads);
        else if (expr.kind == EK::ElementSelect) {
            const auto& select = expr.as<slang::ast::ElementSelectExpression>();
            collectReads(select.value(), reads);
            if (!select.selector().getConstant())
                collectReads(select.selector(), reads);
        } else if (expr.kind == EK::RangeSelect) {
            const auto& select = expr.as<slang::ast::RangeSelectExpression>();
            collectReads(select.value(), reads);
            if (!select.left().getConstant())
                collectReads(select.left(), reads);
        }
        return;
    case EK::UnaryOp:
        collectReads(expr.as<slang::ast::UnaryExpression>().operand(), reads);
        return;
    case EK::BinaryOp: {
        const auto& binary = expr.as<slang::ast::BinaryExpression>();
        collectReads(binary.left(), reads);
        collectReads(binary.right(), reads);
        return;
    }
    case EK::ConditionalOp: {
        const auto& conditional = expr.as<slang::ast::ConditionalExpression>();
        for (const auto& condition : conditional.conditions)
            collectReads(*condition.expr, reads);
        collectReads(conditional.left(), reads);
        collectReads(conditional.right(), reads);
        return;
    }
    case EK::Inside: {
        const auto& inside = expr.as<slang::ast::InsideExpression>();
        collectReads(inside.left(), reads);
        for (const auto* range : inside.rangeList())
            collectReads(*range, reads);
        return;
    }
    case EK::ValueRange: {
        const auto& range = expr.as<slang::ast::ValueRangeExpression>();
        collectReads(range.left(), reads);
        collectReads(range.right(), reads);
        return;
    }
    case EK::SimpleAssignmentPattern:
    case EK::StructuredAssignmentPattern:
    case EK::ReplicatedAssignmentPattern:
    case EK::Concatenation:
        for (const auto* operand : positionalOperands(expr))
            if (operand)
                collectReads(*operand, reads);
        return;
    case EK::Streaming:
        // Order may be unknown, but a streamed first-stage tap still escapes.
        for (const auto& stream : expr.as<slang::ast::StreamingConcatenationExpression>().streams()) {
            collectReads(*stream.operand, reads);
            if (stream.withExpr)
                collectReads(*stream.withExpr, reads);
        }
        return;
    case EK::Replication:
        collectReads(expr.as<slang::ast::ReplicationExpression>().concat(), reads);
        return;
    case EK::Conversion:
        collectReads(expr.as<slang::ast::ConversionExpression>().operand(), reads);
        return;
    case EK::Call: {
        const auto& call = expr.as<slang::ast::CallExpression>();
        if (const auto actual =
                call.arguments().size() == 1 && call.arguments()[0] ? signalBits(*call.arguments()[0]) : std::nullopt;
            actual && actual->exact && !actual->stride &&
            projectCall(call, {}, [&](const auto& arg, BitRange input, BitRange) {
                auto read = *actual;
                read.bits = shifted(input, actual->bits.lo);
                appendSignalReads(std::move(read), arg, reads);
            }))
            return;
        const auto task = taskOutputReads(call);
        for (const auto* arg : task ? std::span<const slang::ast::Expression* const>(task->arguments) : callReads(call))
            if (arg)
                collectReads(*arg, reads);
        // No output taskOutputReads follows reads an inout's incoming value.
        if (!task)
            for (const auto* arg : inoutReads(call))
                collectReads(*arg, reads);
        const auto body = reads.size();
        for (const auto& read : subroutineReads(call)) {
            if (task && !task->keeps(*read.expr))
                continue;
            const FixedIndices fixed(read.fixed);
            collectReads(*read.expr, reads);
        }
        for (auto i = body; i < reads.size(); ++i)
            reads[i].in_body = true;
        return;
    }
    default:
        return;
    }
}

// A signedness cast changes the interpretation of a vector, not its lanes.
const slang::ast::Expression* signednessOperand(const slang::ast::CallExpression& call) {
    if (call.isSystemCall() && call.arguments().size() == 1 &&
        (call.getSubroutineName() == "$signed" || call.getSubroutineName() == "$unsigned") &&
        widthOf(call) == widthOf(*call.arguments()[0]))
        return call.arguments()[0];
    return nullptr;
}

// Project a fixed shift onto its live data and, for a signed right shift,
// the sign bit. The caller keeps the whole fanin for variable or X/Z counts.
bool shiftInputs(const slang::ast::BinaryExpression& op, BitRange want, const auto& emit) {
    using namespace slang::ast;
    using BO = BinaryOperator;
    const bool left = op.op == BO::LogicalShiftLeft || op.op == BO::ArithmeticShiftLeft;
    if (!left && op.op != BO::LogicalShiftRight && op.op != BO::ArithmeticShiftRight)
        return false;
    const auto width = widthOf(op);
    if (!width || width == kAllBits || width != widthOf(op.left()))
        return false;
    const auto* value = op.right().getConstant();
    const auto* literal = op.right().as_if<IntegerLiteral>();
    if (!literal && (!value || !value->isInteger()))
        return false;
    const auto bits = literal ? literal->getValue() : value->integer();
    const auto count = bits.hasUnknown() ? std::nullopt : bits.as<uint64_t>();
    if (!count)
        return false;
    const int64_t n = std::min<uint64_t>(*count, width);
    const auto data = intersect(want, left ? BitRange{n, width} : BitRange{0, width - n});
    if (!data.empty())
        emit(shifted(data, left ? -n : n), data, true);
    if (op.op == BO::ArithmeticShiftRight && op.left().type->isSigned() && want.hi > width - n)
        emit(BitRange{width - 1, width}, intersect(want, {width - n, width}), false);
    return true;
}

// An explicit high-impedance arm contributes no data. Keep its enable and
// project the other arm without assuming that the drivers are exclusive.
bool highImpedance(const slang::ast::Expression& arm) {
    if (const auto* fill = arm.as_if<slang::ast::UnbasedUnsizedIntegerLiteral>())
        return fill->getLiteralValue().value == slang::logic_t::z.value;
    if (const auto* literal = arm.as_if<slang::ast::IntegerLiteral>())
        return literal->getValue().countZs() == widthOf(arm);
    return false;
}

// The signals feeding bits `want` of `expr`'s value. Selects, packed struct
// members, concatenations, replications and conversions pass bits on
// unchanged. A packed mux preserves lane positions but still adds logic.
// Other operations may mix all their inputs. A constant feeds nothing.
void feedingBits(const slang::ast::Expression& expr, BitRange want, std::vector<SignalBits>& reads, bool& logic) {
    using EK = slang::ast::ExpressionKind;
    want = intersect(want, {0, widthOf(expr)});
    if (want.empty())
        return;
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess:
    case EK::ElementSelect:
    case EK::RangeSelect:
        if (auto signal = signalBits(expr)) {
            if (signal->exact)
                signal->bits = intersect(shifted(want, signal->bits.lo), signal->bits);
            logic |= !signal->exact || signal->stride != 0;
            appendSignalReads(std::move(*signal), expr, reads);
            return;
        }
        break;
    case EK::SimpleAssignmentPattern:
    case EK::StructuredAssignmentPattern:
    case EK::ReplicatedAssignmentPattern:
    case EK::Concatenation: {
        const auto operands = svlens::inDeclarationOrder(expr, positionalOperands(expr));
        if (std::any_of(operands.begin(), operands.end(),
                        [](const auto* operand) { return !operand || widthOf(*operand) == kAllBits; }))
            break;
        // In source order; the last operand holds the least significant bits.
        int64_t offset = 0;
        for (const auto* operand : operands)
            offset += widthOf(*operand);
        for (const auto* operand : operands) {
            offset -= widthOf(*operand);
            feedingBits(*operand, shifted(want, -offset), reads, logic);
        }
        return;
    }
    case EK::Call:
        if (const auto* arg = signednessOperand(expr.as<slang::ast::CallExpression>())) {
            feedingBits(*arg, want, reads, logic);
            return;
        }
        if (projectCall(expr.as<slang::ast::CallExpression>(), want,
                        [&](const auto& arg, BitRange input, BitRange) { feedingBits(arg, input, reads, logic); })) {
            logic = true;
            return;
        }
        break;
    case EK::UnaryOp: {
        const auto& op = expr.as<slang::ast::UnaryExpression>();
        if (op.op != slang::ast::UnaryOperator::BitwiseNot)
            break;
        logic = true;
        feedingBits(op.operand(), want, reads, logic);
        return;
    }
    case EK::BinaryOp: {
        const auto& op = expr.as<slang::ast::BinaryExpression>();
        logic = true;
        if (shiftInputs(op, want, [&](BitRange input, BitRange, bool) { feedingBits(op.left(), input, reads, logic); }))
            return;
        if (svlens::hasCarryPrefix(op)) {
            if (want.lo >= svlens::liveSumWidth(op))
                return;
            want.lo = 0;
        } else if (!slang::ast::OpInfo::isBitwise(op.op))
            break;
        feedingBits(op.left(), want, reads, logic);
        feedingBits(op.right(), want, reads, logic);
        return;
    }
    case EK::ConditionalOp: {
        const auto& mux = expr.as<slang::ast::ConditionalExpression>();
        const auto width = widthOf(expr);
        const auto& left = mux.left();
        const auto& right = mux.right();
        if (width == kAllBits || (want.lo == 0 && want.hi == width) || widthOf(left) != width ||
            widthOf(right) != width)
            break;
        // Project direct packed arms. Computed expressions and resizing can
        // expand the number of distinct slices on feedback paths.
        const auto direct = [](const auto& arm) {
            return (arm.kind == EK::NamedValue || arm.kind == EK::RangeSelect) && arm.type->isSimpleBitVector();
        };
        const bool packet = left.kind == EK::NamedValue && right.kind == EK::NamedValue &&
                            ((left.type->isStruct() && right.type->isSimpleBitVector()) ||
                             (right.type->isStruct() && left.type->isSimpleBitVector()));
        if (!packet && !(direct(left) && direct(right)) && !highImpedance(left) && !highImpedance(right))
            break;
        // Every selector bit can affect every output lane.
        for (const auto& condition : mux.conditions)
            collectReads(*condition.expr, reads);
        feedingBits(left, want, reads, logic);
        feedingBits(right, want, reads, logic);
        logic = true;
        return;
    }
    case EK::Replication: {
        const auto& unit = expr.as<slang::ast::ReplicationExpression>().concat();
        const auto width = widthOf(unit);
        if (width <= 0 || width == kAllBits)
            break;
        // A contiguous selection touches at most two partial copies.
        const auto length = want.hi - want.lo;
        if (length >= width)
            feedingBits(unit, {}, reads, logic);
        else {
            const auto start = want.lo % width;
            feedingBits(unit, {start, start + length}, reads, logic);
            if (start + length > width)
                feedingBits(unit, {0, start + length - width}, reads, logic);
        }
        return;
    }
    case EK::Conversion: {
        const auto& operand = expr.as<slang::ast::ConversionExpression>().operand();
        const auto width = widthOf(operand);
        if (width == kAllBits || widthOf(expr) == kAllBits)
            break;
        // Bits past the operand's width are a zero or a sign extension.
        feedingBits(operand, want, reads, logic);
        if (want.hi > width && operand.type->isSigned())
            feedingBits(operand, {width - 1, width}, reads, logic);
        return;
    }
    default:
        break;
    }
    const auto before = reads.size();
    collectReads(expr, reads);
    logic |= reads.size() > before;
}

std::vector<BitRange> merged(std::vector<BitRange> ranges) {
    std::sort(ranges.begin(), ranges.end(), [](const BitRange& a, const BitRange& b) { return a.lo < b.lo; });
    std::vector<BitRange> result;
    for (const auto& range : ranges) {
        if (!result.empty() && range.lo <= result.back().hi)
            result.back().hi = std::max(result.back().hi, range.hi);
        else
            result.push_back(range);
    }
    return result;
}

void appendReadNames(const std::vector<SignalBits>& reads, std::vector<std::string>& names) {
    for (const auto& read : reads)
        if (!read.name.empty() && std::find(names.begin(), names.end(), read.name) == names.end())
            names.push_back(read.name);
}

// The bits read of `name` (a signal, or a struct member path
// such as `pair.lo`, counted in the bits of `pair`), merged; every bit when
// they read none under that name.
std::vector<BitRange> readRanges(const std::vector<SignalBits>& reads, const std::string& name) {
    std::vector<BitRange> ranges;
    for (const auto& read : reads)
        if (read.name == name)
            ranges.push_back(read.bits);
    if (ranges.empty())
        return {BitRange{}};
    return merged(std::move(ranges));
}

// Resolve through the elaborated instance hierarchy. A binding is
// identified by its declaration, instance and bit range. An unrelated
// ancestor net with the same spelling must never short-circuit the walk.

using ScalarPath = FFEdge::ScalarPath;

ScalarPath scalarPath(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    const auto& value = expr.unwrapImplicitConversions();
    if (!expr.type || !value.type || widthOf(expr) != 1 || widthOf(value) != 1 ||
        expr.type->isFourState() != value.type->isFourState())
        return ScalarPath::Unknown;
    if (value.kind == ExpressionKind::NamedValue && value.type->isScalar())
        return ScalarPath::Wire;
    const auto* op = value.as_if<UnaryExpression>();
    if (op && (op->op == UnaryOperator::BitwiseNot || op->op == UnaryOperator::LogicalNot) &&
        op->operand().kind == ExpressionKind::NamedValue && op->operand().type->isScalar())
        return ScalarPath::Inverter;
    return ScalarPath::Unknown;
}

// Compose only wires with a single NOT. Two NOTs also cost two delays.
ScalarPath compose(ScalarPath a, ScalarPath b) {
    if (a == ScalarPath::Wire)
        return b;
    return b == ScalarPath::Wire ? a : ScalarPath::Unknown;
}

// One driver of some bits of a net or variable of an instance: an assign, a
// write in a combinational always block, a net declaration assignment, a
// child instance's output port, or a flop written in a generate block.
struct Driver {
    ScalarPath scalar = ScalarPath::Unknown;
    BitRange target;          // the bits of the net it drives
    bool exact = true;        // false: a dynamic index picks which of `target`
    int64_t offset = 0;       // where `target` starts in the value driven (an LHS concatenation splits one)
    int64_t width = kAllBits; // the width of the part of the LHS driving `target`
    bool logic = false;       // a compound assignment (`x |= y`) computes its value
    const slang::ast::Expression* target_expr = nullptr; // a dynamic write: its index controls
    const slang::ast::Expression* value = nullptr;       // an assign: the value it writes
    const slang::ast::InstanceSymbol* child = nullptr;   // a child output: the child,
    const slang::ast::ValueSymbol* port = nullptr;       // the port's net or variable inside it,
    std::string child_path;                              // and the child's path below the instance
    // A clocked write in a generate block to a variable declared outside it:
    // the flop's path below the instance (the writing scope, then the name).
    std::string flop_path;
    std::vector<const slang::ast::Expression*> guards;
    const slang::ast::Statement* block = nullptr;
    const slang::ast::Statement* choice = nullptr;
    const slang::ast::Statement* arm = nullptr;
    bool loop = false;
};

// A net's drivers by their lowest bit, and the highest bit any of them up to
// each place reaches: a read of a few bits of a net that a generate loop
// writes bit by bit finds its drivers without scanning every entry's.
struct DriverIndex {
    std::vector<uint32_t> order; // positions in the net's driver list
    std::vector<int64_t> reach;
};

// External writes can appear after their targets in elaboration order.
// Index them before caching scalar path evidence in any receiver.
struct DriverInventory {
    std::vector<const slang::ast::InstanceSymbol*> pending;
    std::unordered_set<const slang::ast::ValueSymbol*> external;
};

// Facts about one instance that do not depend on its hierarchical path.
struct InstanceFacts {
    DriverInventory* inventory = nullptr;
    // A bidirectional or opaque terminal can drive an alias or expose a stage.
    std::unordered_set<const slang::ast::ValueSymbol*> opaque;
    std::unordered_map<const slang::ast::ValueSymbol*, std::vector<BitRange>> aliased_bits;
    std::unordered_map<const slang::ast::Symbol*, std::vector<Driver>> drivers;
    std::unordered_map<const slang::ast::Symbol*, DriverIndex> driver_index;
    // Input port (its net or variable) -> its connection in the instantiating scope.
    std::unordered_map<const slang::ast::Symbol*, const slang::ast::Expression*> inputs;
    // The body and its generate blocks -> path below the instance, and back.
    std::unordered_map<const slang::ast::Scope*, std::string> scope_paths;
    std::unordered_map<std::string, const slang::ast::Scope*> scopes;
};
using InstanceFactsCache = std::unordered_map<const slang::ast::InstanceSymbol*, InstanceFacts>;

// The instance being walked and the one instantiating it.
struct InstanceFrame {
    const slang::ast::InstanceSymbol& inst;
    std::string path;
    const InstanceFrame* parent = nullptr;
};

// Records that `lhs` takes the bits of what `source` drives from `offset`
// up, splitting an LHS concatenation into its operands.
void addDriver(const slang::ast::Expression& lhs, int64_t offset, const Driver& source, InstanceFacts& facts) {
    if (lhs.kind == slang::ast::ExpressionKind::Concatenation) {
        const auto operands = lhs.as<slang::ast::ConcatenationExpression>().operands();
        const bool sized = std::none_of(operands.begin(), operands.end(),
                                        [](const auto* operand) { return !operand || widthOf(*operand) == kAllBits; });
        if (sized)
            for (const auto* operand : operands)
                offset += widthOf(*operand);
        // In source order; the last operand takes the least significant bits.
        for (const auto* operand : operands) {
            if (!operand)
                continue;
            if (sized) {
                offset -= widthOf(*operand);
                addDriver(*operand, offset, source, facts);
            } else {
                // Without every width the split is unknown: each operand may
                // take any bit of the value.
                Driver anywhere = source;
                anywhere.exact = false;
                addDriver(*operand, 0, anywhere, facts);
            }
        }
        return;
    }
    auto target = signalBits(lhs);
    if (target && target->external && facts.inventory)
        facts.inventory->external.insert(target->external);
    if (!target || !target->symbol)
        return;
    Driver driver = source;
    driver.exact = source.exact && target->exact;
    if (!target->exact || target->stride) {
        driver.target_expr = &lhs;
        driver.logic = true;
    }
    driver.offset = offset;
    driver.width = widthOf(lhs);
    // Only FF writes have no operand bits to project back to each row.
    if (!driver.flop_path.empty())
        target->mergeWholeRows();
    for (int64_t i = 0; i < target->count; ++i) {
        driver.target = shifted(target->bits, i * target->stride);
        facts.drivers[target->symbol].push_back(driver);
    }
}

class DriverCollector : public slang::ast::ASTVisitor<DriverCollector, true, true> {
public:
    DriverCollector(InstanceFacts& facts, bool delayed) : facts_(facts), delayed_(delayed) {}

    void handle(const slang::ast::AssignmentExpression& assign) {
        Driver source;
        source.value = &assign.right();
        source.logic = assign.isCompound();
        if (!delayed_ && !source.logic && !assign.timingControl &&
            assign.left().kind == slang::ast::ExpressionKind::NamedValue)
            source.scalar = scalarPath(assign.right());
        addDriver(assign.left(), 0, source, facts_);
    }

private:
    InstanceFacts& facts_;
    bool delayed_;
};

// The combinational drivers and child output connections of `scope` and
// the generate blocks inside it.
void collectScopeFacts(const slang::ast::Scope& scope, const std::string& rel_path, InstanceFacts& facts) {
    using SK = slang::ast::SymbolKind;
    DynamicWriters dynamic(scope);
    auto opaque = [&](const slang::ast::Expression* pin) {
        if (!pin)
            return;
        auto visitor = slang::ast::makeVisitor(
            [&](auto&, const slang::ast::NamedValueExpression& ref) { facts.opaque.insert(&ref.symbol); },
            [&](auto&, const slang::ast::HierarchicalValueExpression& ref) {
                if (facts.inventory)
                    facts.inventory->external.insert(&ref.symbol);
            });
        pin->visit(visitor);
    };
    auto bidirectional = [&](const slang::ast::Expression* pin) {
        if (!pin)
            return;
        opaque(pin);
        std::vector<SignalBits> terminals;
        const auto* assign = pin->as_if<slang::ast::AssignmentExpression>();
        collectReads(assign ? assign->left() : *pin, terminals);
        for (const auto& term : terminals)
            if (term.symbol)
                facts.aliased_bits[term.symbol].push_back(term.exact ? term.bits : BitRange{});
    };
    facts.scope_paths.emplace(&scope, rel_path);
    facts.scopes.emplace(rel_path, &scope);
    for (const auto& member : instanceMembers(scope)) {
        switch (member.kind) {
        case SK::NetAlias:
            for (const auto* pin : member.as<slang::ast::NetAliasSymbol>().getNetReferences())
                bidirectional(pin);
            break;
        case SK::PrimitiveInstance:
            for (const auto* pin : member.as<slang::ast::PrimitiveInstanceSymbol>().getPortConnections())
                opaque(pin);
            break;
        case SK::ContinuousAssign: {
            const auto& assign = member.as<slang::ast::ContinuousAssignSymbol>();
            DriverCollector collector(facts, assign.getDelay() != nullptr);
            assign.getAssignment().visit(collector);
            break;
        }
        case SK::Net: {
            // A net declaration assignment drives the net continuously.
            const auto& net = member.as<slang::ast::NetSymbol>();
            if (const auto* init = net.getInitializer()) {
                Driver driver;
                driver.target = {0, widthOf(&net.getType())};
                driver.width = driver.target.hi;
                driver.value = init;
                driver.scalar = scalarPath(*init);
                facts.drivers[&net].push_back(std::move(driver));
            }
            break;
        }
        case SK::ProceduralBlock: {
            const auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
            using PK = slang::ast::ProceduralBlockKind;
            const auto& body = block.getBody();
            const bool combinational =
                block.procedureKind == PK::AlwaysComb || block.procedureKind == PK::AlwaysLatch ||
                (block.procedureKind == PK::Always && body.kind == slang::ast::StatementKind::Timed &&
                 levelSensitive(body.as<slang::ast::TimedStatement>().timing));
            if (combinational) {
                std::vector<AssignInfo> writes;
                collectAssignments(body, writes);
                const AssignInfo* last = nullptr;
                for (const auto& write : writes) {
                    // One driver per assignment; a task output has one per value it can take.
                    if (last && write.assignment == last->assignment &&
                        (!write.assignment->isLValueArg() ||
                         (write.value == last->value && write.guards == last->guards)))
                        continue;
                    last = &write;
                    Driver source;
                    // A task's output argument is written with the value the call gives it.
                    source.value = write.assignment->isLValueArg() ? write.value : &write.assignment->right();
                    source.guards = write.guards;
                    if (block.procedureKind == PK::AlwaysComb && !write.assignment->isCompound() &&
                        !write.assignment->isNonBlocking()) {
                        source.block = &body;
                        source.choice = write.outer_choice;
                        source.arm = write.outer_arm;
                        source.loop = write.in_loop;
                    }
                    source.logic = write.assignment->isCompound() || !source.guards.empty();
                    addDriver(write.assignment->left(), 0, source, facts);
                }
            } else if (block.procedureKind == PK::AlwaysFF || block.procedureKind == PK::Always) {
                // Field and slice writers can have a different name from
                // the aggregate read, even in the same scope.
                std::vector<AssignInfo> writes;
                collectAssignments(body, writes);
                const SliceWriters writers(scope, writes);
                for (const auto& write : writes) {
                    if (!write.target || write.lhs_name.empty() ||
                        (rel_path.empty() && write.target->kind == slang::ast::ExpressionKind::NamedValue))
                        continue;
                    Driver driver;
                    driver.flop_path =
                        rel_path + "." + write.lhs_name + writers.suffix(write.lhs_name, *write.target, dynamic);
                    addDriver(*write.target, 0, driver, facts);
                }
            }
            break;
        }
        case SK::Instance: {
            const auto& child = member.as<slang::ast::InstanceSymbol>();
            if (facts.inventory)
                facts.inventory->pending.push_back(&child);
            Driver source;
            source.child = &child;
            source.child_path = rel_path + "." + instanceName(child);
            for (const auto* conn : child.getPortConnections()) {
                if (!conn || conn->port.kind != SK::Port)
                    continue;
                const auto& port = conn->port.as<slang::ast::PortSymbol>();
                if (port.direction == slang::ast::ArgumentDirection::InOut ||
                    port.direction == slang::ast::ArgumentDirection::Ref)
                    bidirectional(conn->getExpression());
                if (port.direction != slang::ast::ArgumentDirection::Out || !port.internalSymbol ||
                    !slang::ast::ValueSymbol::isKind(port.internalSymbol->kind))
                    continue;
                const auto* expr = conn->getExpression();
                if (!expr || expr->kind != slang::ast::ExpressionKind::Assignment)
                    continue;
                // slang models an output connection as `net = port`.
                source.port = &port.internalSymbol->as<slang::ast::ValueSymbol>();
                const auto& lhs = expr->as<slang::ast::AssignmentExpression>().left();
                source.scalar = scalarPath(lhs);
                addDriver(lhs, 0, source, facts);
            }
            break;
        }
        case SK::GenerateBlock: {
            const auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated)
                break;
            const auto name = gen.getExternalName();
            collectScopeFacts(gen, name.empty() ? rel_path : rel_path + "." + name, facts);
            break;
        }
        case SK::GenerateBlockArray: {
            const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (const auto* entry : array.entries) {
                if (!entry || entry->isUninstantiated)
                    continue;
                collectScopeFacts(*entry, rel_path + "." + generateBlockName(*entry), facts);
            }
            break;
        }
        default:
            break;
        }
    }
}

InstanceFacts collectInstanceFacts(const slang::ast::InstanceSymbol& inst, DriverInventory* inventory = nullptr) {
    InstanceFacts facts;
    facts.inventory = inventory;
    for (const auto* conn : inst.getPortConnections()) {
        if (!conn || conn->port.kind != slang::ast::SymbolKind::Port)
            continue;
        const auto& port = conn->port.as<slang::ast::PortSymbol>();
        if (port.direction != slang::ast::ArgumentDirection::In || !port.internalSymbol)
            continue;
        if (const auto* expr = conn->getExpression())
            facts.inputs.emplace(port.internalSymbol, expr);
    }
    collectScopeFacts(inst.body, "", facts);
    for (const auto& [symbol, drivers] : facts.drivers) {
        auto& index = facts.driver_index[symbol];
        index.order.resize(drivers.size());
        std::iota(index.order.begin(), index.order.end(), 0u);
        std::ranges::stable_sort(index.order, {}, [&](uint32_t i) { return drivers[i].target.lo; });
        int64_t reach = std::numeric_limits<int64_t>::min();
        for (const auto i : index.order)
            index.reach.push_back(reach = std::max(reach, drivers[i].target.hi));
    }
    return facts;
}

// The drivers of any of `bits`, in the order they were collected.
std::vector<const Driver*> driversOf(const std::vector<Driver>& drivers, const DriverIndex& index,
                                     const BitRange& bits) {
    std::vector<uint32_t> found;
    // Every driver before `i` ends at or below bits.lo.
    for (auto i = size_t(std::ranges::partition_point(index.reach, [&](int64_t hi) { return hi <= bits.lo; }) -
                         index.reach.begin());
         i < index.order.size() && drivers[index.order[i]].target.lo < bits.hi; ++i)
        if (!intersect(bits, drivers[index.order[i]].target).empty())
            found.push_back(index.order[i]);
    std::ranges::sort(found);
    std::vector<const Driver*> active;
    for (const auto i : found)
        active.push_back(&drivers[i]);
    return active;
}

// In extended mode, retain both ends of a route. The output offsets here
// are relative to the signal currently being resolved, never to its caller.
struct Origin {
    FFNode* ff = nullptr;
    const slang::ast::ValueSymbol* port = nullptr;
    BitRange source;
    BitRange output;
    bool positional = true;
    bool control = false;
    bool repeated = false;
    bool inactive = false;
    std::string_view operation;
};

struct Projection {
    BitRange output{};
    bool positional = false;
    bool control = false;
    std::string_view operation{};
    bool inactive = false;
    bool splitRows = false;
};

// Keep the regular graph intact while resolving bit routes. Removing a
// read during traversal changes memoization on cycles. Instead, record
// which paths a constant blocked and prune only proven dead edges at the end.
const slang::ast::Expression* maskedOperand(const slang::ast::BinaryExpression& op, BitRange want,
                                            std::vector<BitRange>& live) {
    using namespace slang::ast;
    if (op.op != BinaryOperator::BinaryAnd && op.op != BinaryOperator::BinaryOr)
        return nullptr;
    for (const auto* arg : {&op.left(), &op.right()}) {
        const auto* unary = arg->as_if<UnaryExpression>();
        const bool inverted = unary && unary->op == UnaryOperator::BitwiseNot;
        const auto& value = inverted ? unary->operand() : *arg;
        const auto* fixed = value.getConstant();
        if (const auto* ref = value.as_if<ValueExpressionBase>(); ref && ref->symbol.kind == SymbolKind::Parameter)
            fixed = &ref->symbol.as<ParameterSymbol>().getValue();
        const auto* literal = value.as_if<IntegerLiteral>();
        if (!literal && (!fixed || !fixed->isInteger()))
            continue;
        const auto bits = literal ? literal->getValue() : fixed->integer();
        if (bits.hasUnknown() || bits.getBitWidth() != widthOf(op))
            continue;
        const auto* operand = arg == &op.left() ? &op.right() : &op.left();
        const bool pass = (op.op == BinaryOperator::BinaryAnd) != inverted;
        const auto ones = bits.countOnes();
        if (ones == (pass ? 0u : bits.getBitWidth()))
            return operand;
        // Avoid expanding a huge alternating mask into one route per live bit.
        constexpr int64_t maxMaskBits = 4096;
        if (ones == (pass ? bits.getBitWidth() : 0u) || want.hi - want.lo > maxMaskBits)
            return nullptr;
        for (auto i = want.lo; i < want.hi; ++i) {
            if (bool(bits[int32_t(i)]) != pass)
                continue;
            if (live.empty() || live.back().hi != i)
                live.push_back({i, i + 1});
            else
                ++live.back().hi;
        }
        return operand;
    }
    return nullptr;
}

// Carry a destination slice through each expression to the reads that
// contribute to it. Carry and borrow mix only the prefix through the
// requested slice. This is still a dependency, never a positional copy.
using ReadSink = std::function<void(SignalBits, Projection)>;
void routeReads(const slang::ast::Expression& expr, BitRange want, Projection via, const ReadSink& push) {
    using namespace slang::ast;
    using EK = ExpressionKind;
    const auto selected = intersect(want, {0, widthOf(expr)});
    if (selected.empty())
        return;
    if (via.positional)
        via.output = shifted(selected, via.output.lo - want.lo);
    want = selected;
    auto blocked = [&](const Expression& inactive) {
        std::vector<SignalBits> reads;
        collectReads(inactive, reads);
        for (auto& read : reads)
            push(std::move(read), {via.output, false, false, {}, true});
    };
    if (auto signal = signalBits(expr)) {
        signal->name = referenceName(expr);
        if (signal->exact)
            signal->bits = intersect(shifted(want, signal->bits.lo), signal->bits);
        if (!signal->exact || signal->stride) {
            std::vector<SignalBits> indices;
            collectIndexReads(expr, indices);
            for (auto& index : indices)
                push(std::move(index), {via.output, false, true, "index"});
            via.positional &= signal->exact;
            if (!via.splitRows)
                signal->mergeWholeRows();
            for (int64_t row = 1; row < signal->count; ++row) {
                auto copy = *signal;
                copy.bits = shifted(copy.bits, row * signal->stride);
                push(std::move(copy), via);
            }
        }
        push(std::move(*signal), via);
        return;
    }
    switch (expr.kind) {
    case EK::Call:
        if (const auto* arg = signednessOperand(expr.as<CallExpression>())) {
            routeReads(*arg, want, via, push);
            return;
        }
        if (projectCall(expr.as<CallExpression>(), want, [&](const auto& arg, BitRange input, BitRange output) {
                auto part = via;
                if (via.positional)
                    part.output = shifted(output, via.output.lo - want.lo);
                routeReads(arg, input, part, push);
            }))
            return;
        break;
    case EK::ConditionalOp: {
        const auto& mux = expr.as<ConditionalExpression>();
        if (const auto* chosen = mux.knownSide()) {
            blocked(chosen == &mux.left() ? mux.right() : mux.left());
            routeReads(*chosen, want, via, push);
            return;
        }
        for (const auto& c : mux.conditions)
            routeReads(*c.expr, {}, {via.output, false, true, "?:"}, push);
        via.operation = "?:";
        routeReads(mux.left(), want, via, push);
        routeReads(mux.right(), want, via, push);
        return;
    }
    case EK::BinaryOp: {
        const auto& op = expr.as<BinaryExpression>();
        if (via.operation.empty())
            via.operation = OpInfo::getText(op.op);
        if (shiftInputs(op, want, [&](BitRange input, BitRange output, bool positional) {
                auto part = via;
                if (via.positional)
                    part.output = shifted(output, via.output.lo - want.lo);
                part.positional &= positional;
                routeReads(op.left(), input, part, push);
            }))
            return;
        std::vector<BitRange> live;
        if (const auto* masked = maskedOperand(op, want, live)) {
            blocked(*masked);
            for (const auto range : live) {
                auto part = via;
                if (part.positional)
                    part.output = shifted(range, via.output.lo - want.lo);
                routeReads(*masked, range, part, push);
            }
            return;
        }
        if (svlens::hasCarryPrefix(op)) {
            const auto live = intersect(want, {0, svlens::liveSumWidth(op)});
            if (live.empty())
                return;
            if (via.positional)
                via.output.hi -= want.hi - live.hi;
            via.positional = false;
            want = {0, live.hi};
        } else if (!OpInfo::isBitwise(op.op)) {
            via.positional = false;
            want = {};
        }
        routeReads(op.left(), want, via, push);
        routeReads(op.right(), want, via, push);
        return;
    }
    case EK::UnaryOp: {
        const auto& op = expr.as<UnaryExpression>();
        if (via.operation.empty()) {
            switch (op.op) {
            case UnaryOperator::BitwiseAnd:
                via.operation = "&";
                break;
            case UnaryOperator::BitwiseOr:
                via.operation = "|";
                break;
            case UnaryOperator::BitwiseXor:
                via.operation = "^";
                break;
            case UnaryOperator::BitwiseNand:
                via.operation = "~&";
                break;
            case UnaryOperator::BitwiseNor:
                via.operation = "~|";
                break;
            case UnaryOperator::BitwiseXnor:
                via.operation = "~^";
                break;
            case UnaryOperator::LogicalNot:
                via.operation = "!";
                break;
            default:
                break;
            }
        }
        if (op.op != UnaryOperator::BitwiseNot) {
            via.positional = false;
            want = {};
        }
        routeReads(op.operand(), want, via, push);
        return;
    }
    case EK::SimpleAssignmentPattern:
    case EK::StructuredAssignmentPattern:
    case EK::ReplicatedAssignmentPattern:
    case EK::Concatenation: {
        const auto operands = svlens::inDeclarationOrder(expr, positionalOperands(expr));
        if (std::any_of(operands.begin(), operands.end(),
                        [](const auto* op) { return !op || widthOf(*op) == kAllBits; }))
            break;
        int64_t offset = widthOf(expr);
        if (offset == kAllBits)
            break;
        for (const auto* op : operands) {
            offset -= widthOf(*op);
            routeReads(*op, shifted(want, -offset), via, push);
        }
        return;
    }
    case EK::Conversion: {
        const auto& value = expr.as<ConversionExpression>().operand();
        routeReads(value, want, via, push);
        auto width = widthOf(value);
        if (want.hi > width && width && value.type->isSigned()) {
            if (via.positional)
                via.output.lo += std::max<int64_t>(0, width - want.lo);
            via.positional = false;
            routeReads(value, {width - 1, width}, via, push);
        }
        return;
    }
    case EK::Replication: {
        const auto& value = expr.as<ReplicationExpression>().concat();
        const auto width = widthOf(value);
        if (width > 0 && width != kAllBits && want.hi / width - want.lo / width <= kMaxIndexedRows) {
            for (auto offset = want.lo / width * width; offset < want.hi; offset += width)
                routeReads(value, shifted(want, -offset), via, push);
            return;
        }
        break;
    }
    default:
        break;
    }
    std::vector<SignalBits> reads;
    collectReads(expr, reads);
    via.positional = false;
    for (auto& read : reads)
        push(std::move(read), via);
}

// Logic: an operator, or a user function that does more than return a
// signal or a select of one (a module signal, or an argument that is no
// logic itself), as the same value written in place would be.
bool computedValue(const slang::ast::Expression& expr, int depth = 0) {
    using namespace slang::ast;
    using EK = ExpressionKind;
    const auto& value = expr.unwrapImplicitConversions();
    if (value.kind != EK::Call)
        return value.kind == EK::UnaryOp || value.kind == EK::BinaryOp || value.kind == EK::Inside;
    const auto& call = value.as<CallExpression>();
    if (call.isSystemCall())
        return false;
    const auto* sub = std::get<0>(call.subroutine);
    // A function's value is its return value; a task's, its one output.
    const ValueSymbol* target = sub ? sub->returnValVar : nullptr;
    if (sub && !target) {
        std::vector<const ValueSymbol*> outputs;
        for (const auto* formal : sub->getArguments())
            if (formal->direction == ArgumentDirection::Out)
                outputs.push_back(formal);
        if (outputs.size() == 1)
            target = outputs.front();
    }
    const auto* result = target && depth < 8 ? subroutineResult(*sub, *target) : nullptr;
    if (!result || computedValue(*result, depth + 1))
        return true;
    const auto* root = &result->unwrapImplicitConversions();
    while (true) {
        if (const auto* member = root->as_if<MemberAccessExpression>())
            root = &member->value();
        else if (const auto* element = root->as_if<ElementSelectExpression>())
            root = &element->value();
        else if (const auto* range = root->as_if<RangeSelectExpression>())
            root = &range->value();
        else
            break;
    }
    const auto* ref = root->as_if<NamedValueExpression>();
    if (!ref)
        return false;
    const auto formals = sub->getArguments();
    for (size_t i = 0; i < formals.size() && i < call.arguments().size(); ++i)
        if (&ref->symbol == formals[i])
            return !call.arguments()[i] || computedValue(*call.arguments()[i], depth + 1);
    // A local holds what the body computed into it.
    for (const auto* scope = ref->symbol.getParentScope(); scope; scope = scope->asSymbol().getParentScope())
        if (&scope->asSymbol() == sub)
            return true;
    return false;
}

struct BlockValue {
    std::vector<SignalBits> reads;
    std::vector<std::string> data;
    bool computed = false;
};
struct LocalValue {
    std::vector<std::pair<SignalBits, Projection>> routes;
    bool computed = false;
};
using LocalValues = std::unordered_map<const slang::ast::ValueSymbol*, LocalValue>;

// Snapshot each blocking assignment before the next one can replace its
// operands. A later field read sees only routes into the selected bits.
void expandLocal(const LocalValue& local, BitRange bits, Projection via, const ReadSink& push) {
    for (const auto& [source, route] : local.routes) {
        const auto overlap = intersect(bits, route.output);
        if (overlap.empty())
            continue;
        auto read = source;
        if (route.positional)
            read.bits = shifted(overlap, source.bits.lo - route.output.lo);
        auto part = via;
        if (via.positional)
            part.output = shifted(overlap, via.output.lo - bits.lo);
        part.positional &= route.positional;
        part.control |= route.control;
        if (part.operation.empty())
            part.operation = route.operation;
        push(std::move(read), part);
    }
}

LocalValue captureLocal(const slang::ast::Expression& expr, const LocalValues& locals) {
    LocalValue result;
    result.computed = computedValue(expr);
    auto save = [&](SignalBits read, Projection via) {
        if (!via.inactive)
            result.routes.emplace_back(std::move(read), via);
    };
    routeReads(expr, {}, {{0, widthOf(expr)}, true}, [&](SignalBits read, Projection via) {
        if (const auto it = locals.find(read.symbol); it != locals.end()) {
            result.computed |= it->second.computed;
            expandLocal(it->second, read.bits, via, save);
        } else
            save(std::move(read), via);
    });
    return result;
}

BlockValue connectionReads(const AssignInfo& assign, const LocalValues& locals) {
    BlockValue value;
    // A task call standing for an output reads only what reaches that output.
    const CallOutputScope output(assign.assignment && assign.assignment->isLValueArg() ? assign.assignment : nullptr);
    if (assign.value) {
        collectReads(*assign.value, value.reads);
        value.computed = computedValue(*assign.value);
    }
    if (assign.target)
        collectIndexReads(*assign.target, value.reads);
    for (const auto* guard : assign.guards)
        collectReads(*guard, value.reads);
    // A task output's value can read the task body's module signals: look
    // each up where the task is declared.
    if (assign.assignment && assign.assignment->isLValueArg())
        for (auto& read : value.reads)
            read.in_body = true;
    value.data = assign.rhs_signals;
    if (!locals.empty()) {
        std::vector<SignalBits> expanded;
        for (const auto& read : value.reads) {
            const auto it = locals.find(read.symbol);
            if (it == locals.end()) {
                expanded.push_back(read);
                continue;
            }
            const auto& input = it->second;
            const bool data =
                std::find(assign.rhs_signals.begin(), assign.rhs_signals.end(), read.name) != assign.rhs_signals.end();
            if (data) {
                std::erase(value.data, read.name);
                value.computed |= input.computed;
            }
            expandLocal(input, read.bits, {read.bits, true}, [&](SignalBits source, Projection via) {
                if (data && !via.control && !source.name.empty() &&
                    std::find(value.data.begin(), value.data.end(), source.name) == value.data.end())
                    value.data.push_back(source.name);
                expanded.push_back(std::move(source));
            });
        }
        value.reads = std::move(expanded);
    }
    return value;
}

struct Feed {
    ScalarPath scalar = ScalarPath::Unknown;
    bool incomplete = false;
    std::vector<Origin> origins;
    std::vector<FFNode*> flops;
    bool logic = false;
    bool ambiguous_driver = false;

    // Only completed entries in the bit-tracing memo can lend their
    // storage. They are immutable and live until the walk finishes.
    const std::vector<Origin>* shared = nullptr;
    const std::vector<Origin>& routes() const { return shared ? *shared : origins; }
};

// Merge duplicate dependencies once per net. A linear search per path
// makes every large mux tree quadratic, even through transparent aliases.
void coalesce(Feed& feed) {
    auto& paths = feed.origins;
    if (paths.size() < 2)
        return;
    struct Key {
        FFNode* ff;
        const slang::ast::ValueSymbol* port;
        int64_t srcLo, srcHi, dstLo, dstHi;
        bool control, positional, inactive;
        auto operator<=>(const Key&) const = default;
    };
    auto key = [](const Origin& o) {
        return Key{o.ff,        o.port,    o.source.lo,  o.source.hi, o.output.lo,
                   o.output.hi, o.control, o.positional, o.inactive};
    };
    std::stable_sort(paths.begin(), paths.end(), [&](const auto& l, const auto& r) {
        // Most comparisons in large muxes involve different source flops.
        if (l.ff != r.ff)
            return std::less{}(l.ff, r.ff);
        return key(l) < key(r);
    });
    size_t count = 0;
    for (const auto& origin : paths) {
        if (count && key(paths[count - 1]) == key(origin)) {
            auto& prior = paths[count - 1];
            prior.repeated = true;
            // Equal routes can reach both a guard and an index. Preserve
            // mux evidence and choose a stable witness across sort orders.
            auto rank = [](std::string_view op) { return std::tuple{op != "if" && op != "?:", op.empty(), op}; };
            if (origin.operation != prior.operation && rank(origin.operation) < rank(prior.operation))
                prior.operation = origin.operation;
        } else
            paths[count++] = origin;
    }
    paths.resize(count);
}

void project(Feed& into, const Feed& from, BitRange input, const Projection& via, bool soleCachedInput = false) {
    assert(!into.shared);
    into.incomplete |= from.incomplete;
    into.logic |= from.logic;
    into.ambiguous_driver |= from.ambiguous_driver;
    const auto& routes = from.routes();
    // A pathological expression can produce a Cartesian product of slices.
    // Bound only supplemental bit evidence, never the regular FF graph.
    constexpr size_t maxOrigins = 4096;
    if (into.origins.size() + routes.size() > maxOrigins) {
        into.incomplete = true;
        return;
    }
    // A sole, unmodified input can reuse even a large mux cone.
    // Partial overlaps and shifts still need per-origin projection.
    if (soleCachedInput && into.origins.empty() && via.positional && !via.control && !via.inactive &&
        via.operation.empty() && input.lo == via.output.lo && std::ranges::all_of(routes, [&](const Origin& o) {
            return !o.output.empty() && input.lo <= o.output.lo && o.output.hi <= input.hi;
        })) {
        into.shared = &routes;
        return;
    }
    if (into.origins.empty())
        into.origins.reserve(routes.size());
    for (auto origin : routes) {
        const auto overlap = intersect(origin.output, input);
        if (overlap.empty())
            continue;
        if (origin.positional)
            origin.source = shifted(overlap, origin.source.lo - origin.output.lo);
        origin.output = via.positional ? shifted(overlap, via.output.lo - input.lo) : via.output;
        origin.positional &= via.positional;
        origin.control |= via.control;
        origin.inactive |= via.inactive;
        if (!via.operation.empty())
            origin.operation = via.operation;
        into.origins.push_back(origin);
    }
}

// Adds what feeds a signal reached on the way, `through_logic` when logic
// lies between the two.
void addFeed(Feed& into, const Feed& from, bool through_logic) {
    if (from.flops.empty())
        return;
    into.logic |= through_logic || from.logic;
    // A transparent alias inherits an already deduplicated list.
    if (into.flops.empty()) {
        into.flops = from.flops;
        return;
    }
    for (auto* ff : from.flops)
        if (std::find(into.flops.begin(), into.flops.end(), ff) == into.flops.end())
            into.flops.push_back(ff);
}

struct PortUse {
    BitRange bits;
    FFNode* ff;
    bool reset = false;
};
struct Boundary {
    std::string path;
    bool input = false;
    int64_t width = 1;
    std::vector<PortUse> uses;
};

// A resolution, kept for the rest of the run once final.
struct WalkEntry {
    Feed feed;
    size_t depth = 0;
    bool done = false;
};
using WalkMemo = std::unordered_map<std::string, WalkEntry>;

struct ExtendedWalk {
    std::vector<PortSummary>* summary;
    const ClockDatabase* clocks;
    // Crossing-source fanout at an output port (Port_output) is
    // reported in default mode too; other port findings and the
    // structural port summary stay behind --extended-checks
    // (see reportPorts).
    bool report_output_boundaries = false;
    std::set<std::string> incomplete;
    std::unordered_set<size_t> masked, unmapped;
    WalkMemo memo;
    DriverInventory drivers;
    std::unordered_map<const slang::ast::ValueSymbol*, Boundary> ports;
};

thread_local ExtendedWalk* g_extended = nullptr;
thread_local const InstanceFrame* g_instance_frame = nullptr;
thread_local InstanceFactsCache* g_instance_facts = nullptr;
thread_local WalkMemo* g_walk_memo = nullptr;

// A memory port can select requests from several clients. Only the
// selected write request can supply the write address and data. Derive
// constraints per assignment so a read or a second write stays independent.
struct WriteConditions {
    using Expr = slang::ast::Expression;
    using Symbol = slang::ast::ValueSymbol;
    using Stmt = slang::ast::Statement;
    static constexpr size_t maxAlternatives = 8;
    InstanceFactsCache& cache;
    const InstanceFrame& root;
    const size_t alternative;
    size_t alternatives = 1;
    bool feasible = true;
    std::unordered_set<const Symbol*> high{};
    std::map<std::pair<std::string, const Stmt*>, const Stmt*> arms{};
    std::map<std::pair<std::string, const Driver*>, std::vector<BitRange>> blockedRows{};
    int budget = 2048;

    bool needed(const AssignInfo& assign, const std::vector<SignalBits>& reads) const {
        if (!arms.empty() || !blockedRows.empty())
            return true;
        if (high.empty())
            return false;
        for (auto* guard : assign.guards)
            if (simplify(*guard))
                return true;
        const auto it = cache.find(&root.inst);
        if (it == cache.end())
            return false;
        for (const auto& read : reads) {
            const auto drivers = it->second.drivers.find(read.symbol);
            if (drivers != it->second.drivers.end())
                for (const auto& d : drivers->second)
                    if (d.value && simplify(*d.value))
                        return true;
        }
        return false;
    }

    void require(const Expr& expr) {
        using namespace slang::ast;
        if (const auto* op = expr.as_if<BinaryExpression>(); op && op->op == BinaryOperator::LogicalAnd) {
            require(op->left());
            require(op->right());
        } else if (widthOf(expr) == 1) {
            if (const auto* ref = expr.as_if<NamedValueExpression>())
                high.insert(&ref->symbol);
            if (zero(root, expr, 0, 0, true))
                feasible = false;
        }
    }

    // Follow a single bit through exact connections. Unknowns, dynamic
    // drivers and depth limits prove nothing.
    bool zero(const InstanceFrame& frame, const Expr& expr, int64_t bit, int depth, bool required) {
        using namespace slang::ast;
        if (depth > 64 || --budget < 0 || bit < 0 || bit >= widthOf(expr))
            return false;
        if (const auto* fixed = expr.getConstant(); fixed && fixed->isInteger())
            return fixed->integer()[int32_t(bit)].value == 0;
        if (const auto* lit = expr.as_if<IntegerLiteral>())
            return lit->getValue()[int32_t(bit)].value == 0;
        if (const auto* lit = expr.as_if<UnbasedUnsizedIntegerLiteral>())
            return lit->getLiteralValue().value == 0;
        if (const auto* cast = expr.as_if<ConversionExpression>();
            cast && expr.type->isIntegral() && cast->operand().type->isIntegral())
            return zero(frame, cast->operand(), bit, depth + 1, required);
        if (const auto* concat = expr.as_if<ConcatenationExpression>()) {
            auto offset = widthOf(expr);
            for (const auto* part : concat->operands()) {
                if (widthOf(*part) == kAllBits)
                    return false;
                offset -= widthOf(*part);
                if (bit >= offset)
                    return zero(frame, *part, bit - offset, depth + 1, required);
            }
        }
        const auto sig = signalBits(expr);
        return sig && sig->symbol && sig->exact && !sig->stride &&
               zeroBit(frame, *sig->symbol, sig->bits.lo + bit, depth + 1, required);
    }

    // The final value of a priority grant does not constrain an earlier
    // value sampled by another assignment within the same block.
    static bool readsIntermediate(const Stmt& block, const Symbol& symbol) {
        std::vector<AssignInfo> writes;
        collectAssignments(block, writes);
        bool overwritten = false;
        for (auto it = writes.rbegin(); it != writes.rend(); ++it) {
            const auto target = signalBits(*it->target);
            overwritten |= target && target->symbol == &symbol;
            if (!overwritten && !it->in_loop)
                continue;
            if (std::ranges::any_of(connectionReads(*it, {}).reads,
                                    [&](const SignalBits& r) { return r.symbol == &symbol; }))
                return true;
        }
        return false;
    }

    bool zeroBit(const InstanceFrame& frame, const Symbol& symbol, int64_t bit, int depth, bool required) {
        if (depth > 64 || --budget < 0)
            return false;
        if (!cache.contains(&frame.inst))
            cache.emplace(&frame.inst, collectInstanceFacts(frame.inst));
        const auto& facts = cache.at(&frame.inst);
        const auto found = facts.drivers.find(&symbol);
        if (found == facts.drivers.end()) {
            const auto input = facts.inputs.find(&symbol);
            return frame.parent && input != facts.inputs.end() &&
                   zero(*frame.parent, *input->second, bit, depth + 1, required);
        }
        const auto unique = std::ranges::count_if(found->second, [&](const Driver& d) {
                                return bit >= d.target.lo && bit < d.target.hi;
                            }) == 1;
        std::vector<const Driver*> candidates;
        const Stmt* block = nullptr;
        bool defaultZero = false;
        for (const auto& d : found->second) {
            if (bit < d.target.lo || bit >= d.target.hi)
                continue;
            if (!d.exact || d.target_expr || !d.flop_path.empty() || (d.logic && !d.block))
                return false;
            const auto lane = bit - d.target.lo + d.offset;
            if (d.child) {
                const InstanceFrame child{*d.child, frame.path + d.child_path, &frame};
                return unique && zeroBit(child, *d.port, lane, depth + 1, required);
            }
            if (!d.value)
                return false;
            if (unique && !d.choice && !d.loop)
                return zero(frame, *d.value, lane, depth + 1, required);
            if (!d.block || (block && block != d.block) || (!block && readsIntermediate(*d.block, symbol)))
                return false;
            block = d.block;
            if (zero(frame, *d.value, lane, depth + 1, false)) {
                defaultZero |= !d.choice && !d.loop;
            } else {
                if (!required || !d.choice || candidates.size() >= maxAlternatives)
                    return false;
                const auto selected = arms.find({frame.path, d.choice});
                if (d.loop || selected == arms.end() || selected->second == d.arm)
                    candidates.push_back(&d);
            }
        }
        if (!defaultZero)
            return false;
        if (candidates.empty())
            return true;
        // Enumerate one mutually exclusive choice per write. Independent
        // or repeated decisions retain all their dependencies.
        const auto* live = candidates.front();
        if (candidates.size() > 1) {
            if (alternatives != 1 ||
                std::ranges::any_of(candidates, [&](const Driver* d) { return d->loop || d->choice != live->choice; }))
                return false;
            alternatives = candidates.size();
            live = candidates.at(alternative);
        }
        const auto lane = bit - live->target.lo + live->offset;
        if (!live->loop) {
            arms.emplace(std::make_pair(frame.path, live->choice), live->arm);
            return zero(frame, *live->value, lane, depth + 1, true);
        } else {
            // A priority loop copies a packed request as a unit. A row
            // with a zero write bit cannot win a write. Keep every grant.
            const auto row = signalBits(live->value->unwrapImplicitConversions());
            if (row && row->symbol && row->stride && row->exact && row->stride == live->width &&
                row->bits.hi - row->bits.lo == row->stride && lane < row->stride) {
                for (int64_t i = 0; i < row->count; ++i) {
                    auto bits = shifted(row->bits, i * row->stride);
                    if (zeroBit(frame, *row->symbol, bits.lo + lane, depth + 1, false))
                        blockedRows[{frame.path, live}].push_back(bits);
                }
            }
        }
        return false;
    }

    bool excluded(const InstanceFrame& frame, const Driver& driver, const std::vector<Driver>& drivers) const {
        if (!driver.choice || driver.loop)
            return false;
        const auto selected = arms.find({frame.path, driver.choice});
        // Without a default this may be a latch holding an earlier value.
        return selected != arms.end() && selected->second != driver.arm &&
               std::ranges::any_of(drivers, [&](const Driver& d) {
                   return d.block == driver.block && !d.choice && !d.loop && d.exact &&
                          d.target.lo <= driver.target.lo && d.target.hi >= driver.target.hi;
               });
    }

    // An asserted guard is already traced separately as a control.
    const Expr* simplify(const Expr& expr) const {
        using namespace slang::ast;
        auto asserted = [&](const Expr& arg) {
            const auto* ref = arg.as_if<NamedValueExpression>();
            return ref && high.contains(&ref->symbol);
        };
        if (const auto* mux = expr.as_if<ConditionalExpression>(); mux && mux->conditions.size() == 1 &&
                                                                   !mux->conditions.front().pattern &&
                                                                   asserted(*mux->conditions.front().expr))
            return &mux->left();
        if (const auto* op = expr.as_if<BinaryExpression>(); op && op->op == BinaryOperator::LogicalOr) {
            if (asserted(op->left()))
                return &op->left();
            if (asserted(op->right()))
                return &op->right();
        }
        return nullptr;
    }
};

// A child input wired to a literal can disable a bypass around a
// register. Resolve the actual on this instance, never on the definition.
const slang::ast::Expression* tiedMuxArm(const slang::ast::Expression& expr, const InstanceFacts& facts) {
    using namespace slang::ast;
    const auto* mux = expr.as_if<ConditionalExpression>();
    if (!mux || mux->conditions.size() != 1 || mux->conditions.front().pattern)
        return nullptr;
    const auto* pin = mux->conditions.front().expr->as_if<NamedValueExpression>();
    if (!pin || widthOf(*pin) != 1 || facts.drivers.contains(&pin->symbol) || facts.opaque.contains(&pin->symbol))
        return nullptr;
    const auto binding = facts.inputs.find(&pin->symbol);
    if (binding == facts.inputs.end())
        return nullptr;
    const auto* bit = binding->second->unwrapImplicitConversions().as_if<IntegerLiteral>();
    if (!bit || bit->isDeclaredUnsized || widthOf(*bit) != 1 || bit->getValue().hasUnknown())
        return nullptr;
    return bit->getValue().countOnes() ? &mux->left() : &mux->right();
}

const InstanceFacts& factsOf(InstanceFactsCache& cache, const slang::ast::InstanceSymbol& inst) {
    auto it = cache.find(&inst);
    if (it == cache.end())
        it = cache.emplace(&inst, collectInstanceFacts(inst)).first;
    return it->second;
}

// Resolves signals through the instance hierarchy, depth first on a stack of
// its own, so a long chain of assigns does not deepen the call stack. Each
// (instance, signal, bits) is resolved once per run and kept, except while
// it lies on a combinational loop through a signal still being resolved
// (Tarjan-style: only the loop's first signal is kept). A resolution stops
// taking up new signals after kMaxExpansions; what it found before is kept
// as final.
class HierarchyWalk {
public:
    HierarchyWalk(const std::unordered_map<std::string, FFNode*>& output_map, WalkMemo& memo, InstanceFactsCache& facts,
                  const WriteConditions* write = nullptr)
        : output_map_(output_map), memo_(memo), facts_(facts), write_(write) {}

    // Bits `bits` of `name` as read in `scope` (a generate path, empty for
    // the body) of `frame`'s instance. A struct member's path (`pair.lo`,
    // with `bits` counted in `pair`) starts at a signal of the scope; any
    // other name with a dot is a hierarchical reference, naming its flop.
    Feed resolveName(const InstanceFrame& frame, const std::string& scope, const std::string& name,
                     const BitRange& bits) {
        const auto dot = name.find('.');
        if (const auto* symbol = lookup(frame, scope, name.substr(0, dot)))
            return resolve(frame, SignalBits{symbol, {}, bits});
        Feed feed;
        if (dot != std::string::npos)
            if (auto it = output_map_.find(name); it != output_map_.end())
                feed.flops.push_back(it->second);
        return feed;
    }

    Feed trace(const InstanceFrame& frame, const SignalBits& signal) { return resolve(frame, signal); }

    // Inspect both the excluded and surviving routes. A loop (for example
    // a prefix arbiter) can prevent exact bit projection, but reachability
    // only needs to visit each signal slice once per state.
    std::unordered_set<FFNode*> excludedSources(const AssignInfo& assign) {
        std::vector<Pending> todo;
        auto push = [&](SignalBits read, Projection via) {
            todo.push_back({&write_->root, std::move(read), false, via});
        };
        routeReads(*assign.value, {}, {}, push);
        std::vector<SignalBits> indices;
        collectIndexReads(*assign.target, indices);
        for (auto& index : indices)
            push(std::move(index), {});
        for (const auto* guard : assign.guards) {
            const auto* selected = write_->simplify(*guard);
            routeReads(*guard, {}, {.inactive = selected != nullptr}, push);
            if (selected)
                routeReads(*selected, {}, {}, push);
        }
        std::unordered_set<std::string> visited;
        std::unordered_set<FFNode*> blocked, live;
        while (!todo.empty()) {
            auto here = std::move(todo.back());
            todo.pop_back();
            auto key = keyOf(*here.frame, here.signal);
            key += here.via.inactive ? '0' : '1';
            if (!visited.insert(std::move(key)).second)
                continue;
            if (visited.size() > 4096)
                return {};
            Task task;
            expand(*here.frame, here.signal, task);
            for (const auto& origin : task.feed.origins)
                if (origin.ff)
                    (here.via.inactive ? blocked : live).insert(origin.ff);
            for (auto& step : task.pending) {
                step.via.inactive |= here.via.inactive;
                todo.push_back(std::move(step));
            }
        }
        for (auto* ff : live)
            blocked.erase(ff);
        return blocked;
    }

private:
    static constexpr size_t kMaxExpansions = 100000;
    static constexpr size_t kNoLoop = std::numeric_limits<size_t>::max();

    // A signal to resolve for the one being resolved, and whether logic lies
    // between the two.
    struct Pending {
        const InstanceFrame* frame;
        SignalBits signal;
        bool logic = false;
        Projection via;
    };

    // A signal being resolved: what it found so far and what is left.
    struct Task {
        std::string key;
        Feed feed;
        std::vector<Pending> pending;
        size_t next = 0;
        size_t low = kNoLoop; // the lowest depth of a signal still being resolved that it reaches
    };

    // The net or variable `name` names in `scope` of `frame`'s instance or a
    // scope enclosing it there; null for anything else.
    const slang::ast::ValueSymbol* lookup(const InstanceFrame& frame, const std::string& scope,
                                          const std::string& name) {
        const auto& facts = factsOf(facts_, frame.inst);
        for (std::string at = scope;;) {
            if (const auto it = facts.scopes.find(at); it != facts.scopes.end()) {
                if (const auto* symbol = it->second->find(name)) {
                    if (symbol->kind == slang::ast::SymbolKind::Port)
                        symbol = symbol->as<slang::ast::PortSymbol>().internalSymbol;
                    if (!symbol || !slang::ast::ValueSymbol::isKind(symbol->kind))
                        return nullptr;
                    return &symbol->as<slang::ast::ValueSymbol>();
                }
            }
            if (at.empty())
                return nullptr;
            at.erase(at.rfind('.'));
        }
    }

    static std::string keyOf(const InstanceFrame& frame, const SignalBits& signal) {
        std::string key = frame.path;
        key += '\n';
        if (!signal.symbol)
            key += '@';
        key += std::to_string(reinterpret_cast<std::uintptr_t>(signal.symbol ? signal.symbol : signal.external));
        key += '\n';
        key += std::to_string(signal.bits.lo);
        key += ':';
        key += std::to_string(signal.bits.hi);
        return key;
    }

    static void acceptRoutes(Feed& into, const Feed& cached, const std::deque<Task>& stack) {
        if (stack.empty()) {
            into.scalar = cached.scalar;
            into.incomplete = cached.incomplete;
            into.logic = cached.logic;
            into.ambiguous_driver = cached.ambiguous_driver;
            into.shared = &cached.routes();
            return;
        }
        const auto& parent = stack.back();
        const auto& step = parent.pending[parent.next - 1];
        into.scalar = parent.pending.size() == 1 ? compose(into.scalar, cached.scalar) : ScalarPath::Unknown;
        project(into, cached, step.signal.bits, step.via, parent.pending.size() == 1);
    }

    Feed resolve(const InstanceFrame& frame, const SignalBits& signal) {
        Feed result;
        size_t result_low = kNoLoop;
        std::deque<Task> stack; // growing it keeps references to its tasks
        visit(Pending{&frame, signal}, result, result_low, stack);
        while (!stack.empty()) {
            auto& task = stack.back();
            if (task.next < task.pending.size()) {
                const auto pending = task.pending[task.next++];
                visit(pending, task.feed, task.low, stack);
                continue;
            }
            const size_t depth = stack.size() - 1;
            Task done = std::move(task);
            stack.pop_back();
            Feed& into = stack.empty() ? result : stack.back().feed;
            size_t& into_low = stack.empty() ? result_low : stack.back().low;
            if (tracing()) {
                done.feed.incomplete |= done.low < depth;
                if (done.pending.size() > 1)
                    coalesce(done.feed);
            }
            if (const auto entry = memo_.find(done.key); tracing() || done.low >= depth) {
                entry->second.feed = done.feed;
                entry->second.done = true;
                if (tracing()) {
                    acceptRoutes(into, entry->second.feed, stack);
                    continue;
                }
            } else {
                // On a loop through a signal below it on the stack: resolved
                // anew when reached again.
                memo_.erase(entry);
                into_low = std::min(into_low, done.low);
            }
            const bool logic = !stack.empty() && stack.back().pending[stack.back().next - 1].logic;
            addFeed(into, done.feed, logic);
        }
        return result;
    }

    // Takes up `pending` for the signal whose feed is `into`: a kept
    // resolution, a loop back to a signal still being resolved, or a new
    // task on the stack.
    void visit(const Pending& pending, Feed& into, size_t& into_low, std::deque<Task>& stack) {
        auto key = keyOf(*pending.frame, pending.signal);
        if (const auto found = memo_.find(key); found != memo_.end()) {
            if (found->second.done) {
                if (tracing())
                    acceptRoutes(into, found->second.feed, stack);
                else
                    addFeed(into, found->second.feed, pending.logic);
            } else {
                into.incomplete = true;
                into_low = std::min(into_low, found->second.depth);
            }
            return;
        }
        if (expansions_ >= kMaxExpansions) {
            into.incomplete = true;
            return;
        }
        ++expansions_;
        memo_[key].depth = stack.size();
        Task task;
        task.key = std::move(key);
        expand(*pending.frame, pending.signal, task);
        stack.push_back(std::move(task));
    }

    bool tracing() const { return g_extended && &memo_ == &g_extended->memo; }

    void addFlop(Feed& feed, FFNode* ff, BitRange bits, int64_t base = 0) {
        if (tracing())
            feed.origins.push_back({ff, nullptr, shifted(bits, -base), bits});
        else if (std::find(feed.flops.begin(), feed.flops.end(), ff) == feed.flops.end())
            feed.flops.push_back(ff);
    }

    // A hierarchical read can name a wire rather than the FF that drives
    // it. Enter its elaborated instance, including parent frames so that
    // an input port there still resolves to the correct actual argument.
    const InstanceFrame* ownerOf(const slang::ast::ValueSymbol& symbol) {
        std::vector<const slang::ast::InstanceSymbol*> path;
        for (auto* scope = symbol.getParentScope(); scope;) {
            const auto* body = scope->getContainingInstance();
            if (!body || !body->parentInstance)
                break;
            path.push_back(body->parentInstance);
            scope = body->parentInstance->getParentScope();
        }
        const InstanceFrame* parent = nullptr;
        for (const auto* inst : std::views::reverse(path))
            parent = &frames_.emplace_back(*inst, inst->getHierarchicalPath(), parent);
        return parent;
    }

    // The flop `signal` is, or the signals feeding it.
    void expand(const InstanceFrame& frame, const SignalBits& signal, Task& task) {
        if (!signal.symbol) {
            if (!signal.external)
                return;
            if (auto it = output_map_.find(signal.external->getHierarchicalPath()); it != output_map_.end())
                addFlop(task.feed, it->second, signal.bits);
            else if (const auto* owner = ownerOf(*signal.external))
                expand(*owner, {signal.external, {}, signal.bits}, task);
            return;
        }
        const auto& symbol = *signal.symbol;
        const auto& facts = factsOf(facts_, frame.inst);
        // The generate scope declaring the signal; none: not of this instance.
        auto declared = facts.scope_paths.end();
        for (const auto* scope = symbol.getParentScope(); scope && declared == facts.scope_paths.end();
             scope = scope->asSymbol().getParentScope())
            declared = facts.scope_paths.find(scope);
        if (declared == facts.scope_paths.end())
            return;
        const auto* net = symbol.as_if<slang::ast::NetSymbol>();
        const bool scalar = tracing() && symbol.getType().isScalar() && !facts.opaque.contains(&symbol) &&
                            !g_extended->drivers.external.contains(&symbol) &&
                            (!net || (net->netType.netKind == slang::ast::NetType::Wire && !net->getDelay()));
        if (auto it = output_map_.find(frame.path + declared->second + "." + std::string(symbol.name));
            it != output_map_.end()) {
            if (scalar && !facts.drivers.contains(&symbol) && !facts.inputs.contains(&symbol))
                task.feed.scalar = ScalarPath::Wire;
            addFlop(task.feed, it->second, signal.bits);
            return;
        }
        const auto bits = intersect(signal.bits, {0, widthOf(&symbol.getType())});
        if (bits.empty())
            return;

        if (tracing() &&
            (facts.opaque.contains(&symbol) || (facts.inputs.contains(&symbol) && facts.drivers.contains(&symbol))))
            task.feed.logic = true;
        // A bidirectional alias can import a driver that is invisible to
        // the assignment walk. Only the connected lanes lose the witness.
        if (tracing() && !facts.aliased_bits.empty()) {
            if (auto it = facts.aliased_bits.find(&symbol); it != facts.aliased_bits.end())
                task.feed.ambiguous_driver =
                    std::ranges::any_of(it->second, [&](BitRange range) { return !intersect(range, bits).empty(); });
        }
        if (tracing() && !frame.parent) {
            const auto port = g_extended->ports.find(&symbol);
            if (port != g_extended->ports.end() && port->second.input) {
                task.feed.logic |= facts.drivers.contains(&symbol);
                task.feed.origins.push_back({nullptr, &symbol, bits, bits});
                return;
            }
        }

        // A driven net takes the drivers of the bits read: child outputs,
        // assigns and combinational writes.
        if (const auto drivers = facts.drivers.find(&symbol); drivers != facts.drivers.end()) {
            const auto active = driversOf(drivers->second, facts.driver_index.at(&symbol), bits);
            // Even a constant driver can contend with a scalar alias without
            // leaving a second FF origin. Check only drivers of the bits read.
            if (tracing() && active.size() > 1)
                task.feed.ambiguous_driver = true;
            if (scalar && active.size() == 1 && active.front()->exact && !facts.inputs.contains(&symbol))
                task.feed.scalar = active.front()->scalar;
            for (const auto* driver : active) {
                if (!driver->flop_path.empty()) {
                    if (const auto it = output_map_.find(frame.path + driver->flop_path);
                        it != output_map_.end() &&
                        std::find(task.feed.flops.begin(), task.feed.flops.end(), it->second) == task.feed.flops.end())
                        addFlop(task.feed, it->second, intersect(bits, driver->target), driver->target.lo);
                    continue;
                }
                // Another driver of some of the same bits makes a multiplexer.
                bool logic = driver->logic || !driver->exact;
                for (const auto* other : active)
                    logic |= other != driver && !intersect(intersect(driver->target, other->target), bits).empty();
                // Bit positions alone cannot prove a transparent alias. A
                // second constant driver or inversion can leave one origin.
                if (tracing())
                    task.feed.logic |=
                        logic || driver->child || !driver->value ||
                        driver->value->unwrapImplicitConversions().kind != slang::ast::ExpressionKind::NamedValue;
                const auto value_bits =
                    driver->exact ? shifted(intersect(bits, driver->target), driver->offset - driver->target.lo)
                                  : BitRange{driver->offset,
                                             driver->width == kAllBits ? kAllBits : driver->offset + driver->width};
                if (driver->child) {
                    const auto& child = frames_.emplace_back(*driver->child, frame.path + driver->child_path, &frame);
                    const auto& type = driver->port->getType();
                    const auto width = widthOf(&type);
                    const auto target = intersect(bits, driver->target);
                    const auto direct = intersect(value_bits, {0, width});
                    if (!direct.empty())
                        task.pending.push_back(
                            {&child, SignalBits{driver->port, {}, direct}, logic, {target, driver->exact}});
                    if (value_bits.hi > width && width > 0 && type.isSigned()) {
                        auto extension = target;
                        if (driver->exact)
                            extension.lo += std::max<int64_t>(0, width - value_bits.lo);
                        task.pending.push_back(
                            {&child, SignalBits{driver->port, {}, {width - 1, width}}, logic, {extension, false}});
                    }
                    continue;
                }
                if (tracing()) {
                    const bool disabled = write_ && write_->excluded(frame, *driver, drivers->second);
                    auto push = [&](SignalBits read, Projection via) {
                        via.inactive |= disabled;
                        task.pending.push_back({&frame, std::move(read), logic, via});
                    };
                    const auto target = intersect(bits, driver->target);
                    const auto* selected = write_ && frame.path == write_->root.path && !driver->block && !driver->logic
                                               ? write_->simplify(*driver->value)
                                               : nullptr;
                    if (!selected && frame.parent && !driver->block && !driver->logic)
                        selected = tiedMuxArm(*driver->value, facts);
                    if (selected) {
                        routeReads(*driver->value, value_bits, {target, driver->exact, false, {}, true}, push);
                        routeReads(*selected, value_bits, {target, driver->exact}, push);
                    } else if (write_ && driver->loop && write_->blockedRows.contains({frame.path, driver})) {
                        const auto& blocked = write_->blockedRows.at({frame.path, driver});
                        routeReads(*driver->value, value_bits, {target, driver->exact, false, {}, false, true},
                                   [&](SignalBits read, Projection via) {
                                       if (!via.control && read.stride) {
                                           for (auto row : blocked)
                                               if (row.lo <= read.bits.lo && row.hi >= read.bits.hi)
                                                   via.inactive = true;
                                       }
                                       push(std::move(read), via);
                                   });
                    } else
                        routeReads(*driver->value, value_bits, {target, driver->exact}, push);
                    for (const auto* guard : driver->guards)
                        routeReads(*guard, {}, {target, false, true, "if"}, push);
                    if (driver->target_expr) {
                        std::vector<SignalBits> indices;
                        collectIndexReads(*driver->target_expr, indices);
                        for (auto& index : indices)
                            push(std::move(index), {target, false, true, "index"});
                    }
                    continue;
                }
                std::vector<SignalBits> reads;
                feedingBits(*driver->value, value_bits, reads, logic);
                if (driver->target_expr)
                    collectIndexReads(*driver->target_expr, reads);
                for (const auto* guard : driver->guards)
                    collectReads(*guard, reads);
                for (auto& read : reads)
                    task.pending.push_back(Pending{&frame, std::move(read), logic});
            }
            return;
        }

        // An input port takes its connection in the instantiating scope.
        if (const auto input = facts.inputs.find(&symbol); input != facts.inputs.end() && frame.parent) {
            std::vector<SignalBits> reads;
            bool logic = false;
            if (tracing()) {
                if (scalar)
                    task.feed.scalar = scalarPath(*input->second);
                task.feed.logic |=
                    input->second->unwrapImplicitConversions().kind != slang::ast::ExpressionKind::NamedValue;
                routeReads(*input->second, bits, {bits, true}, [&](SignalBits read, Projection via) {
                    task.pending.push_back({frame.parent, std::move(read), false, via});
                });
                return;
            }
            feedingBits(*input->second, bits, reads, logic);
            for (auto& read : reads)
                task.pending.push_back(Pending{frame.parent, std::move(read), logic});
        }
    }

    const std::unordered_map<std::string, FFNode*>& output_map_;
    WalkMemo& memo_;
    InstanceFactsCache& facts_;
    const WriteConditions* write_;
    std::deque<InstanceFrame> frames_; // the child instances entered, kept while the walk runs
    size_t expansions_ = 0;
};

// A source must be blocked in every possible write. If any walk cannot
// prove an exclusion, keep all dependencies.
std::unordered_set<FFNode*> excludedWriteSources(const AssignInfo& assign, const std::vector<SignalBits>& reads,
                                                 const std::unordered_map<std::string, FFNode*>& output_map) {
    std::unordered_set<FFNode*> excluded;
    size_t alternatives = 1;
    for (size_t i = 0; i < alternatives; ++i) {
        WriteConditions conditions{*g_instance_facts, *g_instance_frame, i};
        for (const auto* guard : assign.required)
            conditions.require(*guard);
        alternatives = conditions.alternatives;
        // Another required guard may be zero on this arm (req && we).
        if (!conditions.feasible)
            continue;
        if (!conditions.needed(assign, reads))
            return {};
        HierarchyWalk walk(output_map, g_extended->memo, *g_instance_facts, &conditions);
        auto blocked = walk.excludedSources(assign);
        if (excluded.empty())
            excluded = std::move(blocked);
        else
            std::erase_if(excluded, [&](FFNode* ff) { return !blocked.contains(ff); });
        if (excluded.empty())
            break;
    }
    return excluded;
}

// Enters an instance for the hierarchy walk while its edges are collected.
class InstanceFrameScope {
public:
    InstanceFrameScope(const slang::ast::InstanceSymbol& inst, const std::string& path)
        : frame_{inst, path, g_instance_frame}, saved_(g_instance_frame) {
        g_instance_frame = &frame_;
    }
    ~InstanceFrameScope() { g_instance_frame = saved_; }
    InstanceFrameScope(const InstanceFrameScope&) = delete;
    InstanceFrameScope& operator=(const InstanceFrameScope&) = delete;

private:
    InstanceFrame frame_;
    const InstanceFrame* saved_;
};

} // namespace

// The flops feeding the reads of `sig_name` at `scope_path` (the
// instance being walked or a generate block inside it), found by walking the
// instance hierarchy (see above). Sets has_comb when the path goes through
// logic.
static void resolveThroughHierarchy(const std::string& sig_name, const std::string& scope_path,
                                    const std::vector<SignalBits>& reads,
                                    const std::unordered_map<std::string, FFNode*>& output_map,
                                    std::vector<FFNode*>& result, bool& has_comb) {
    const auto* frame = g_instance_frame;
    if (!frame || !g_instance_facts || !g_walk_memo || !scope_path.starts_with(frame->path))
        return;
    const auto scope = scope_path.substr(frame->path.size());
    if (!scope.empty() && scope.front() != '.')
        return;
    HierarchyWalk walk(output_map, *g_walk_memo, *g_instance_facts);
    const auto ref =
        std::ranges::find_if(reads, [&](const auto& read) { return read.external && read.name == sig_name; });
    for (const auto& bits : readRanges(reads, sig_name)) {
        const auto feed = ref == reads.end() ? walk.resolveName(*frame, scope, sig_name, bits)
                                             : walk.trace(*frame, {nullptr, ref->external, bits});
        for (auto* ff : feed.flops)
            if (std::find(result.begin(), result.end(), ff) == result.end())
                result.push_back(ff);
        has_comb |= feed.logic;
    }
}

namespace {

std::string portSlice(const Boundary& port, const slang::ast::Type& type, BitRange bits) {
    if (port.width <= 1 || port.width == kAllBits)
        return port.path;
    // Only simple vectors have one declared index per packed bit.
    auto index = [&](int64_t bit) {
        if (type.hasFixedRange()) {
            const auto range = type.getFixedRange();
            if (range.width() == port.width)
                bit = range.right + (range.isLittleEndian() ? bit : -bit);
        }
        return std::to_string(bit);
    };
    return port.path + "[" + (bits.hi > bits.lo + 1 ? index(bits.hi - 1) + ":" : "") + index(bits.lo) + "]";
}

void traceAssignment(const AssignInfo& assign, FFNode* dest, const std::unordered_map<FFNode*, size_t>& incoming,
                     std::vector<FFEdge>& edges, const std::unordered_map<std::string, FFNode*>& outputs,
                     const LocalValues& locals) {
    auto target = signalBits(*assign.target);
    const auto width = std::max(dest->bitSpan(), 1);
    const bool fixed = target && target->exact && !target->stride && target->bits.hi <= width;
    const auto slice = fixed ? target->bits : BitRange{0, width};
    HierarchyWalk walk(outputs, g_extended->memo, *g_instance_facts);
    Feed feed;
    auto resolve = [&](const SignalBits& signal, Projection via) {
        const auto from = walk.trace(*g_instance_frame, signal);
        if (dest->scalar_load && assign.value && locals.empty())
            feed.scalar = compose(scalarPath(*assign.value), from.scalar);
        project(feed, from, signal.bits, via);
    };
    auto push = [&](const SignalBits& signal, Projection via) {
        if (const auto local = locals.find(signal.symbol); local != locals.end()) {
            expandLocal(local->second, signal.bits, via, resolve);
        } else
            resolve(signal, via);
    };
    if (const auto shift = fixed && assign.assignment ? packedShift(*assign.assignment) : std::nullopt;
        shift && (assign.target == shift->tail || assign.target == shift->pipe)) {
        // The tail takes the high word of the old pipe. The low words of
        // the full RHS feed the pipe, including the new first stage.
        const int64_t offset = assign.target == shift->tail ? widthOf(*shift->pipe) : 0;
        routeReads(assign.assignment->right(), shifted(slice, offset), {slice, true}, push);
    } else if (assign.value)
        routeReads(*assign.value, {}, {slice, fixed && widthOf(*assign.value) == slice.hi - slice.lo}, push);
    else if (assign.assignment)
        routeReads(assign.assignment->right(), {}, {slice, false}, push);
    if (feed.scalar != ScalarPath::Unknown && !feed.incomplete && !feed.ambiguous_driver && fixed &&
        feed.origins.size() == 1 && assign.guards.empty() && target->symbol) {
        const auto& facts = factsOf(*g_instance_facts, g_instance_frame->inst);
        const auto it = incoming.find(feed.origins.front().ff);
        if (it != incoming.end() && !facts.drivers.contains(target->symbol) && !facts.opaque.contains(target->symbol) &&
            !g_extended->drivers.external.contains(target->symbol))
            edges[it->second].scalar_path = feed.scalar;
    }
    // Inspect the sampled expression before adding the assignment guards.
    // A local FF and an unconstrained input can share one RHS wire.
    dest->samples_input |= feed.incomplete || std::ranges::any_of(feed.origins, [](const Origin& origin) {
                               return origin.port && !origin.inactive;
                           });
    if (g_extended->summary && width == 1 && (dest->nonblocking_copy || dest->unconditional_logic_load) &&
        !feed.incomplete && feed.origins.size() == 2 && feed.origins[0].port != feed.origins[1].port &&
        std::ranges::all_of(feed.origins, [dest](const Origin& o) {
            return (o.port || (o.ff && o.ff != dest)) && !o.control && !o.inactive && o.positional &&
                   o.source.hi == o.source.lo + 1 && (o.operation == "^" || o.operation == "&" || o.operation == "|");
        })) {
        for (const auto& o : feed.origins)
            if (o.port)
                dest->input_logic_sources.push_back(
                    portSlice(g_extended->ports.at(o.port), o.port->getType(), o.source));
    }
    if (g_extended->summary && dest->nonblocking_copy && !dest->storage_depth && assign.value && !feed.incomplete &&
        !feed.logic && feed.origins.size() == 1) {
        const auto& origin = feed.origins.front();
        const auto kind = assign.value->unwrapImplicitConversions().kind;
        const bool plain = !origin.inactive && !origin.control && !origin.repeated && origin.positional &&
                           origin.operation.empty() && origin.output.lo == 0 && origin.output.hi == width;
        if (plain && origin.ff && kind == slang::ast::ExpressionKind::NamedValue && origin.source.lo == 0 &&
            origin.source.hi == width && origin.ff->width == width)
            dest->copied_from = origin.ff;
        if (plain && origin.port &&
            (kind == slang::ast::ExpressionKind::NamedValue ||
             (width == 1 && kind == slang::ast::ExpressionKind::ElementSelect))) {
            const auto& port = g_extended->ports.at(origin.port);
            const auto& type = origin.port->getType();
            const bool whole = port.width == width && origin.source.lo == 0 && origin.source.hi == width;
            const bool singleBit = width == 1 && kind == slang::ast::ExpressionKind::ElementSelect &&
                                   origin.source.hi == origin.source.lo + 1;
            if ((whole && width == 1) || ((whole || singleBit) && type.isIntegral() && type.hasFixedRange() &&
                                          type.getFixedRange().width() == port.width)) {
                dest->input_port = portSlice(port, type, origin.source);
            }
        }
    }
    bool indexed = false;
    if (target && (!target->exact || target->stride)) {
        std::vector<SignalBits> indices;
        collectIndexReads(*assign.target, indices);
        // A bounded loop can still be an unconditional bit-for-bit copy.
        indexed = !dest->plain_capture && !indices.empty();
        for (const auto& index : indices)
            push(index, {slice, false, true, "index"});
    }
    for (const auto* guard : assign.guards) {
        if (dest->reset && dest->reset->is_async) {
            std::vector<SignalBits> reads;
            collectReads(*guard, reads);
            if (reads.size() == 1 && reads[0].symbol &&
                reads[0].symbol->getHierarchicalPath() == dest->reset->declared_path)
                continue;
        }
        routeReads(*guard, {}, {slice, false, true, "if"}, push);
    }
    if (feed.incomplete)
        g_extended->incomplete.insert(dest->hier_path);
    coalesce(feed);
    for (const auto& origin : feed.origins) {
        if (origin.inactive) {
            if (const auto it = incoming.find(origin.ff); it != incoming.end())
                g_extended->masked.insert(it->second);
            continue;
        }
        if (origin.port) {
            if (g_extended->summary)
                g_extended->ports.at(origin.port).uses.push_back({origin.source, dest});
            continue;
        }
        const auto it = incoming.find(origin.ff);
        if (it == incoming.end())
            continue;
        auto& edge = edges[it->second];
        edge.indexed_write |= indexed;
        edge.mux_select |= origin.control && (origin.operation == "?:" || origin.operation == "if");
        edge.reconvergent |= origin.repeated;
        if (!origin.operation.empty())
            edge.operation = origin.operation;
        auto src = intersect(origin.source, {0, std::max(1, origin.ff->bitSpan())});
        auto dst = intersect(origin.output, slice);
        if (src.empty() || dst.empty()) {
            // A dynamic memory write can represent multiple rows in one
            // FF node. A live read outside its recorded width still counts.
            g_extended->unmapped.insert(it->second);
            continue;
        }
        BitRoute route{int(src.lo), int(src.hi),    int(dst.lo),
                       int(dst.hi), origin.control, origin.positional && src.hi - src.lo == dst.hi - dst.lo};
        if (std::find(edge.bit_routes.begin(), edge.bit_routes.end(), route) == edge.bit_routes.end())
            edge.bit_routes.push_back(route);
    }
}

void registerPorts(const slang::ast::InstanceSymbol& inst) {
    using namespace slang::ast;
    for (const auto* sym : inst.body.getPortList()) {
        if (!sym || sym->kind != SymbolKind::Port)
            continue;
        const auto& port = sym->as<PortSymbol>();
        if (!port.internalSymbol || !ValueSymbol::isKind(port.internalSymbol->kind) ||
            (port.direction != ArgumentDirection::In && port.direction != ArgumentDirection::Out))
            continue;
        const auto& value = port.internalSymbol->as<ValueSymbol>();
        g_extended->ports.emplace(&value, Boundary{std::string(inst.name) + "." + std::string(port.name),
                                                   port.direction == ArgumentDirection::In, widthOf(&value.getType())});
    }
}

void reportPorts(const slang::ast::InstanceSymbol& inst, const std::unordered_map<std::string, FFNode*>& outputs,
                 std::vector<CrossingReport>& results, std::vector<OutputRoute>& routes,
                 const std::vector<FFEdge>& edges) {
    const InstanceFrame frame{inst, std::string(inst.name)};
    HierarchyWalk walk(outputs, g_extended->memo, *g_instance_facts);
    std::map<std::string, CrossingReport> findings;
    // Default mode (no structural summary) only reports an output whose
    // participating drivers include a crossing source: that flop's raw
    // value escapes combinationally at the port while another copy is
    // synchronized into a receiving domain. An output that merely
    // combines independent drivers from several domains (synchronized
    // status bits, say) is an external-contract review item and stays
    // extended-only, like Port_input.
    std::set<const FFNode*> crossing_sources;
    if (!g_extended->summary) {
        for (const auto& edge : edges) {
            if (!edge.source || !edge.dest || !edge.source->domain || !edge.dest->domain)
                continue;
            const bool same = g_extended->clocks
                                  ? g_extended->clocks->sameCaptureDomain(*edge.source->domain, *edge.dest->domain)
                                  : edge.source->domain->canonical_name == edge.dest->domain->canonical_name;
            if (!same)
                crossing_sources.insert(edge.source);
        }
    }
    // A declared asynchronous input can be shared across domains even
    // when its guard has been removed from the data dependency graph.
    if (g_extended->summary && g_extended->clocks && !g_extended->clocks->sgdc_reset_pins.empty()) {
        std::unordered_map<std::string, Boundary*> resets;
        for (auto& [_, port] : g_extended->ports)
            if (port.input && port.width == 1 && g_extended->clocks->sgdc_resets.contains(port.path))
                resets.emplace(port.path, &port);
        for (const auto& [_, ff] : outputs) {
            const auto* pin = g_extended->clocks->declaredReset(*ff);
            if (!pin)
                continue;
            if (auto it = resets.find(pin->path); it != resets.end())
                it->second->uses.push_back({{0, 1}, ff, true});
        }
    }
    // A top-level port and a nested reset receiver can name the same FF.
    // Require both an exact data route and an unbroken chain of direct
    // aliases. Inversion and mux inputs can preserve positions without identity.
    const auto* clocks = g_extended->clocks;
    std::unordered_map<std::string, std::string_view> parents;
    if (g_extended->summary && clocks && !clocks->sgdc_resets.empty()) {
        auto link = [&](const std::string& src, const std::string& dest) {
            if (auto [it, inserted] = parents.emplace(dest, src); !inserted)
                it->second = {};
        };
        for (const auto& [src, dests] : clocks->directed_aliases)
            for (const auto& dest : dests)
                link(src, dest);
        for (const auto& [src, dest] : clocks->output_slice_aliases)
            link(src, dest);
    }
    for (auto& [symbol, port] : g_extended->ports) {
        std::vector<std::string> aliases;
        if (!port.input) {
            const auto from = walk.trace(frame, {symbol, {}, {0, port.width}});
            if (from.incomplete)
                g_extended->incomplete.insert(port.path);
            if (!parents.empty() && port.width == 1 && !from.incomplete && !from.ambiguous_driver &&
                from.routes().size() == 1) {
                const auto& route = from.routes().front();
                if (route.ff && route.ff->width == 1 && route.positional && !route.control && !route.repeated &&
                    !route.inactive && route.operation.empty() && clocks->declaredReset(*route.ff)) {
                    std::string pin = port.path;
                    std::unordered_set<std::string> seen;
                    while (pin != route.ff->hier_path && seen.insert(pin).second) {
                        const auto link = parents.find(pin);
                        if (link == parents.end() || link->second.empty() ||
                            clocks->ambiguous_reset_routes.contains(pin))
                            break;
                        pin = link->second;
                        aliases.push_back(pin);
                    }
                    if (pin != route.ff->hier_path)
                        aliases.clear();
                    std::ranges::reverse(aliases);
                }
            }
            for (const auto& origin : from.routes())
                if (origin.ff && !origin.inactive) {
                    port.uses.push_back({origin.output, origin.ff});
                    const auto src = intersect(origin.source, {0, std::max(1, origin.ff->bitSpan())});
                    if (src.empty() || origin.output.hi > std::numeric_limits<int>::max())
                        continue;
                    routes.push_back({origin.ff,
                                      port.path,
                                      {int(src.lo), int(src.hi), int(origin.output.lo), int(origin.output.hi),
                                       origin.control, origin.positional},
                                      std::string(origin.operation)});
                }
        }
        if (!g_extended->summary && !g_extended->report_output_boundaries)
            continue;
        if (g_extended->summary) {
            std::set<std::string> names;
            for (const auto& use : port.uses)
                if (use.ff->domain)
                    names.insert(use.ff->domain->canonical_name);
            g_extended->summary->push_back({port.path, port.input, {names.begin(), names.end()}, std::move(aliases)});
        }
        // An output combining last drivers from several domains has no
        // FF-to-FF crossing to catch it. When a participating driver is
        // itself a crossing source, its raw value fans out past the
        // synchronizer, so that Port_output case is a default check
        // (filtered below). An input captured in several domains is
        // often the intended contract (reset, configuration,
        // quasi-static), so Port_input stays an extended review hint.
        if (!g_extended->report_output_boundaries || (port.input && !g_extended->summary))
            continue;
        std::set<int64_t> cuts;
        for (auto& use : port.uses) {
            cuts.insert(use.bits.lo);
            cuts.insert(use.bits.hi);
        }
        for (auto lo = cuts.begin(); lo != cuts.end() && std::next(lo) != cuts.end(); ++lo) {
            const auto hi = *std::next(lo);
            std::map<std::string, FFNode*> endpoints;
            std::set<ClockDomain*> domains;
            bool reset = false, data = false;
            for (auto& use : port.uses) {
                if (!use.ff->domain || use.bits.lo > *lo || use.bits.hi < hi)
                    continue;
                reset |= use.reset;
                data |= !use.reset;
                domains.insert(use.ff->domain);
                endpoints.emplace(use.ff->hier_path, use.ff);
            }
            if (domains.size() < 2)
                continue;
            // A tag-pair exception can make only two of three clocks
            // asynchronous. Comparing every clock to one reference misses it.
            if (g_extended->clocks && std::ranges::all_of(domains, [&](const auto* a) {
                    return std::ranges::all_of(
                        domains, [&](const auto* b) { return g_extended->clocks->sameCaptureDomain(*a, *b); });
                }))
                continue;
            if (!g_extended->summary && std::ranges::none_of(endpoints, [&](const auto& endpoint) {
                    return crossing_sources.contains(endpoint.second);
                }))
                continue;
            const auto key = portSlice(port, symbol->getType(), {*lo, hi});
            auto& r = findings[key];
            r.rule = port.input ? "Port_input" : "Port_output";
            r.id = "CAUTION-PORT-0";
            r.category = ViolationCategory::Caution;
            r.severity = Severity::Medium;
            r.relationship = "port_boundary";
            if (reset)
                r.rationale = data ? "Input drives reset pins and data in multiple clock domains. Receivers: "
                                   : "Input drives reset pins in multiple clock domains. Receivers: ";
            else
                r.rationale = port.input ? "Input sampled by multiple clock domains. First captures: "
                                         : "Output combines multiple clock domains. Last drivers: ";
            for (const auto& [path, ff] : endpoints) {
                if (!r.path.empty())
                    r.rationale += ", ";
                r.path.push_back(path);
                r.rationale += path + " (" + ff->domain->canonical_name + ")";
            }
            auto* first = endpoints.begin()->second;
            r.source_signal = port.input ? key : first->hier_path;
            r.dest_signal = port.input ? first->hier_path : key;
            r.source_domain = port.input ? nullptr : first->domain;
            r.dest_domain = port.input ? first->domain : nullptr;
            if (reset)
                r.recommendation = data ? "[Port_input] Review reset release and data synchronization in each domain."
                                        : "[Port_input] Check reset release in each receiving domain.";
            else
                r.recommendation =
                    "[" + r.rule +
                    "] Review the external timing contract and synchronization in every receiving domain.";
        }
    }
    for (auto& [_, r] : findings)
        results.push_back(std::move(r));
}
} // namespace

// The signals that reads in a called subroutine's body name by `name` where
// the reading block's scope names another signal or none by it: a module
// function's `a`, called in a generate block that declares its own `a`.
static std::vector<const slang::ast::ValueSymbol*>
hiddenBodyReads(const std::vector<SignalBits>& reads, const std::string& name, const slang::ast::Scope& scope) {
    using SK = slang::ast::SymbolKind;
    std::vector<const slang::ast::ValueSymbol*> hidden;
    const auto root = std::string_view(name).substr(0, name.find('.'));
    const slang::ast::Symbol* visible = nullptr;
    for (const auto* at = &scope; at && !visible; at = at->asSymbol().getParentScope()) {
        visible = at->find(root);
        if (at->asSymbol().kind == SK::InstanceBody)
            break;
    }
    for (const auto& read : reads) {
        if (!read.in_body || !read.symbol || read.name != name || read.symbol == visible ||
            std::find(hidden.begin(), hidden.end(), read.symbol) != hidden.end())
            continue;
        const auto kind = read.symbol->getParentScope()->asSymbol().kind;
        if (kind == SK::InstanceBody || kind == SK::GenerateBlock)
            hidden.push_back(read.symbol);
    }
    return hidden;
}

// The flops feeding the bits `reads` read of `symbol`, found from where the
// symbol is declared.
static void resolveSymbol(const slang::ast::ValueSymbol& symbol, const std::vector<SignalBits>& reads,
                          const std::unordered_map<std::string, FFNode*>& output_map, std::vector<FFNode*>& result,
                          bool& has_comb) {
    if (!g_instance_frame || !g_instance_facts || !g_walk_memo)
        return;
    std::vector<BitRange> ranges;
    for (const auto& read : reads)
        if (read.symbol == &symbol)
            ranges.push_back(read.bits);
    HierarchyWalk walk(output_map, *g_walk_memo, *g_instance_facts);
    for (const auto& bits : merged(std::move(ranges))) {
        const auto feed = walk.trace(*g_instance_frame, SignalBits{&symbol, {}, bits});
        for (auto* ff : feed.flops)
            if (std::find(result.begin(), result.end(), ff) == result.end())
                result.push_back(ff);
        has_comb |= feed.logic;
    }
}

// A first reset stage must feed only its successor. Named asynchronous
// controls, clocks and primitive terminals can consume it without a data
// edge. Use the same bit walk as ordinary reads, including through logic.
static void markPinSources(const slang::ast::Expression& expr,
                           const std::unordered_map<std::string, FFNode*>& output_map) {
    std::vector<SignalBits> reads;
    collectReads(expr, reads);
    HierarchyWalk walk(output_map, *g_walk_memo, *g_instance_facts);
    for (const auto& read : reads)
        for (auto* ff : walk.trace(*g_instance_frame, read).flops)
            ff->drives_event_or_primitive = true;
}

static void markPrimitiveSources(const slang::ast::PrimitiveInstanceSymbol& inst,
                                 const std::unordered_map<std::string, FFNode*>& output_map) {
    for (const auto* pin : inst.getPortConnections())
        if (pin)
            markPinSources(*pin, output_map);
}

// The module body and generate scopes use the same rules for indexed
// destinations and for controls shared with the data being written.
static void processBlockEdges(
    const slang::ast::Statement& body, const slang::ast::Scope& scope, DynamicWriters& dynamic, const std::string& path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    std::vector<FFEdge>& edges) {
    if (const auto* timed = body.as_if<slang::ast::TimedStatement>()) {
        auto events = slang::ast::makeVisitor([&](auto&, const slang::ast::SignalEventControl& event) {
            if (event.edge != slang::ast::EdgeKind::None) {
                markPinSources(event.expr, output_map);
                if (event.iffCondition)
                    markPinSources(*event.iffCondition, output_map);
            }
        });
        timed->timing.visit(events);
    }
    std::vector<AssignInfo> assignments;
    collectAssignments(body, assignments);
    const auto temps = blockTemporaries(assignments);
    LocalValues localValues;
    const SliceWriters writers(scope, assignments);
    std::unordered_map<FFNode*, std::unordered_map<FFNode*, size_t>> incoming;
    for (auto& assign : assignments) {
        if (assign.target)
            assign.lhs_name += writers.suffix(assign.lhs_name, *assign.target, dynamic);
        const auto* ref = assign.target->as_if<slang::ast::NamedValueExpression>();
        if (ref && std::find(temps.begin(), temps.end(), &ref->symbol) != temps.end()) {
            localValues[&ref->symbol] = captureLocal(*assign.value, localValues);
            continue;
        }
        auto value = connectionReads(assign, localValues);
        const auto dataCount = value.data.size();
        assign.rhs_signals = std::move(value.data);
        appendReadNames(value.reads, assign.rhs_signals);
        const auto writer = output_map.find(path + "." + assign.lhs_name);
        if (writer == output_map.end())
            continue;
        auto* dest = writer->second;
        std::unordered_set<FFNode*> excluded;
        if (g_extended && g_instance_frame && localValues.empty() && !assign.required.empty() && assign.value) {
            const auto target = signalBits(*assign.target);
            if (target && (!target->exact || target->stride))
                excluded = excludedWriteSources(assign, value.reads, output_map);
        }
        auto& sources = incoming[dest];
        for (size_t i = 0; i < assign.rhs_signals.size(); ++i) {
            const auto& name = assign.rhs_signals[i];
            const bool control = i >= dataCount;
            // Asynchronous reset pins have their own provenance checks.
            if (control && dest->reset && dest->reset->is_async && dest->reset->hier_path == path + "." + name)
                continue;
            std::vector<FFNode*> resolved;
            bool logic = !control && value.computed;
            const auto hidden = hiddenBodyReads(value.reads, name, scope);
            for (const auto* symbol : hidden)
                resolveSymbol(*symbol, value.reads, output_map, resolved, logic);
            const bool named =
                hidden.empty() || std::any_of(value.reads.begin(), value.reads.end(), [&](const auto& read) {
                    return read.name == name && std::find(hidden.begin(), hidden.end(), read.symbol) == hidden.end();
                });
            if (named)
                resolveThroughHierarchy(name, path, value.reads, output_map, resolved, logic);
            for (auto* source : resolved) {
                if (!source || source == dest || excluded.contains(source))
                    continue;
                auto [it, inserted] = sources.emplace(source, edges.size());
                if (!inserted) {
                    auto& prior = edges[it->second];
                    prior.has_comb_logic |= logic;
                    prior.control_only &= control;
                    continue;
                }
                FFEdge edge;
                edge.source = source;
                edge.dest = dest;
                edge.comb_path = assign.rhs_signals;
                edge.has_comb_logic = logic;
                edge.control_only = control;
                edges.push_back(std::move(edge));
            }
        }
        if (g_extended && g_instance_frame)
            traceAssignment(assign, dest, sources, edges, output_map, localValues);
    }
}

static void processInstanceEdges(const slang::ast::InstanceSymbol& inst, const std::string& inst_path,
                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                 std::vector<FFEdge>& edges);

static void processScopeForEdges(const slang::ast::Scope& scope, const std::string& path,
                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                 std::vector<FFEdge>& edges) {
    using namespace slang::ast;
    DynamicWriters dynamic(scope);
    for (auto& member : instanceMembers(scope)) {
        if (member.kind == SymbolKind::Instance) {
            auto& child = member.as<InstanceSymbol>();
            processInstanceEdges(child, path + "." + instanceName(child), output_map, edges);
        } else if (member.kind == SymbolKind::PrimitiveInstance) {
            markPrimitiveSources(member.as<PrimitiveInstanceSymbol>(), output_map);
        } else if (member.kind == SymbolKind::ProceduralBlock) {
            auto& block = member.as<ProceduralBlockSymbol>();
            if (block.procedureKind == ProceduralBlockKind::AlwaysFF ||
                block.procedureKind == ProceduralBlockKind::Always)
                processBlockEdges(block.getBody(), scope, dynamic, path, output_map, edges);
        }
    }
    // Generate scopes share the instance frame. Preserve the order in
    // which regular members and generated members contribute edges.
    for (auto& member : scope.members()) {
        if (member.kind == SymbolKind::GenerateBlock) {
            auto& gen = member.as<GenerateBlockSymbol>();
            if (gen.isUninstantiated)
                continue;
            const std::string name = gen.getExternalName();
            processScopeForEdges(gen, name.empty() ? path : path + "." + name, output_map, edges);
        } else if (member.kind == SymbolKind::GenerateBlockArray) {
            for (auto* entry : member.as<GenerateBlockArraySymbol>().entries)
                if (entry && !entry->isUninstantiated)
                    processScopeForEdges(*entry, path + "." + generateBlockName(*entry), output_map, edges);
        }
    }
}

static void processInstanceEdges(const slang::ast::InstanceSymbol& inst, const std::string& inst_path,
                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                 std::vector<FFEdge>& edges) {
    const InstanceFrameScope frame(inst, inst_path);
    // An opaque tap also invalidates isolation in the default data checks.
    if (g_extended && g_instance_facts && g_walk_memo) {
        for (const auto* pin : factsOf(*g_instance_facts, inst).opaque) {
            HierarchyWalk walk(output_map, *g_walk_memo, *g_instance_facts);
            for (auto* ff :
                 walk.trace(*g_instance_frame, SignalBits{pin, {}, {0, widthOf(&pin->getType())}, true, {}}).flops)
                ff->drives_event_or_primitive = true;
        }
    }
    processScopeForEdges(inst.body, inst_path, output_map, edges);
}

void ConnectivityBuilder::findFFtoFFEdges(const std::unordered_map<std::string, FFNode*>& output_map,
                                          std::vector<CrossingReport>* boundaries, std::vector<OutputRoute>* outputs) {
    // Instance facts and resolutions for resolveThroughHierarchy, shared by
    // the whole walk.
    InstanceFactsCache instance_facts;
    WalkMemo walk_memo;
    g_instance_facts = &instance_facts;
    g_walk_memo = &walk_memo;
    struct ResetFacts {
        ~ResetFacts() {
            g_instance_facts = nullptr;
            g_walk_memo = nullptr;
        }
    } reset_facts;

    if (g_extended) {
        auto& inventory = g_extended->drivers;
        for (const auto* top : compilation_.getRoot().topInstances)
            if (top)
                inventory.pending.push_back(top);
        while (!inventory.pending.empty()) {
            auto* inst = inventory.pending.back();
            inventory.pending.pop_back();
            instance_facts.emplace(inst, collectInstanceFacts(*inst, &inventory));
        }
    }
    // The elaborated tops only, as in FFClassifier::analyze().
    for (const auto* inst : compilation_.getRoot().topInstances) {
        if (!inst)
            continue;
        if (g_extended)
            registerPorts(*inst);
        processInstanceEdges(*inst, std::string(inst->name), output_map, edges_);
        if (g_extended) {
            reportPorts(*inst, output_map, *boundaries, *outputs, edges_);
            g_extended->ports.clear();
        }
    }
}

void ConnectivityBuilder::analyzeWithRoutes(std::vector<OutputRoute>& outputs, std::vector<CrossingReport>* boundaries,
                                            std::vector<PortSummary>* ports, const ClockDatabase* clocks) {
    ExtendedWalk context{ports, clocks, boundaries != nullptr};
    std::vector<CrossingReport> unused;
    g_extended = &context;
    struct Restore {
        ~Restore() { g_extended = nullptr; }
    } restore;
    const auto drivers = buildFFOutputMap();
    findFFtoFFEdges(drivers, boundaries ? boundaries : &unused, &outputs);
    if (ports && drivers.size() != ff_nodes_.size()) {
        // The graph keeps one representative per path. An alias must have
        // one procedural writer even if several writers share that path.
        std::unordered_set<std::string_view> ambiguous;
        for (const auto& ff : ff_nodes_)
            if (drivers.at(ff->hier_path) != ff.get())
                ambiguous.insert(ff->hier_path);
        for (auto& port : *ports)
            if (!port.driver_aliases.empty() && ambiguous.contains(port.driver_aliases.front()))
                port.driver_aliases.clear();
    }
    // A live use on any assignment to the same FF wins. Keep unresolved
    // edges when a loop or resource limit interrupted the bit walk.
    for (const auto index : context.masked) {
        auto& edge = edges_[index];
        if (edge.bit_routes.empty() && !context.unmapped.contains(index) &&
            !context.incomplete.contains(edge.dest->hier_path))
            edge.source = nullptr;
    }
    std::erase_if(edges_, [](const FFEdge& edge) { return !edge.source; });
    for (auto& edge : edges_)
        edge.bit_mapping_missing = edge.bit_routes.empty();
    if (!ports || !boundaries)
        return;
    std::sort(ports->begin(), ports->end(), [](const auto& left, const auto& right) { return left.port < right.port; });
    if (!context.incomplete.empty()) {
        CrossingReport r;
        r.rule = "Setup_trace";
        r.id = "INFO-TRACE-0";
        r.category = ViolationCategory::Info;
        r.severity = Severity::Info;
        r.relationship = "not_applicable";
        r.source_signal = "bit routes";
        r.dest_signal = "FF inputs and outputs";
        r.path.assign(context.incomplete.begin(), context.incomplete.end());
        r.rationale =
            std::to_string(r.path.size()) + " FFs or outputs have incomplete bit evidence (loop or traversal limit).";
        r.recommendation = "[Setup_trace] Check the affected logic in a smaller scope.";
        boundaries->push_back(std::move(r));
    }
}

void ConnectivityBuilder::analyze() {
    auto output_map = buildFFOutputMap();
    findFFtoFFEdges(output_map);
}

const std::vector<FFEdge>& ConnectivityBuilder::getEdges() const {
    return edges_;
}

} // namespace sv_cdccheck
