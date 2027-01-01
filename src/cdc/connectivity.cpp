#include "bit_model.h"
#include "clock_rules.h"
#include "instance_members.h"
#include "logic_paths.h"
#include "PackedOperands.h"
#include "packed_projection.h"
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
#include "slang/ast/EvalContext.h"
#include "slang/ast/Statement.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/util/SmallVector.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstdint>
#include <deque>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <ranges>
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
        auto& last = map[ff->hier_path];
        ff->same_path = last;
        last = ff.get();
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
// kAllBits for "up to the top" when svlens does not know the width (a
// string, a dynamic array).
constexpr int64_t kAllBits = std::numeric_limits<int64_t>::max();
// Larger arrays keep the conservative whole-array dependency to bound
// the number of candidate drivers per dynamic select.
constexpr int64_t kMaxIndexedRows = TraceGap::maxRows;

struct BitRange {
    int64_t lo = 0;
    int64_t hi = kAllBits;
    bool empty() const { return lo >= hi; }
    bool operator==(const BitRange&) const = default;
};

BitRange intersect(const BitRange& a, const BitRange& b) {
    return {std::max(a.lo, b.lo), std::min(a.hi, b.hi)};
}

// `bits` moved up by `delta`: where a part of one value lands in another.
BitRange shifted(const BitRange& bits, int64_t delta) {
    return {bits.lo + delta, bits.hi == kAllBits ? kAllBits : bits.hi + delta};
}

int64_t widthOf(const slang::ast::Type* type) {
    return type && type->isFixedSize() ? static_cast<int64_t>(type->getSelectableWidth()) : kAllBits;
}

int64_t widthOf(const slang::ast::Expression& expr) {
    return widthOf(expr.type);
}

// A uniform RAM can repeat a column slice across all rows or a run of
// variable address bits. Keep the two powers separate from inner selects.
struct WordRead {
    static constexpr uint8_t all = UINT8_MAX;
    uint8_t shift = 0;
    uint8_t power = 0;

    explicit operator bool() const { return power != 0; }
    auto operator<=>(const WordRead&) const = default;
};

// A signal read or written: a variable, net or port of an instance, or a
// hierarchical reference to a declaration in another scope, and its bits.
struct SignalBits {
    const slang::ast::ValueSymbol* symbol = nullptr;
    const slang::ast::ValueSymbol* external = nullptr; // named by a path, such as bus.valid
    BitRange bits;
    bool exact = true; // false: a dynamic index or a member of an unpacked union picks some of `bits`
    std::string name;  // collectReads only: the read's name, as referenceName gives it
    // A member of rows[i] can come from the same field of any row.
    int64_t stride = 0;
    int64_t count = 1;
    bool below = false; // of an inout port: only what its instance and those inside it drive
    bool row_limit = false;
    WordRead word_read;
    // A widened read can still exclude a writer by declared row address.
    uint32_t row_mask = 0, row_value = 0;
    // A widened array read may still select a fixed set of packed columns.
    uint32_t column_lo = 0, column_hi = 0;
    std::vector<int64_t> offsets; // only for non-contiguous dimensions such as a[i].rows[j]
    bool operator==(const SignalBits&) const = default;

    const slang::ast::ValueSymbol* signal() const { return symbol ? symbol : external; }
    bool uncertainSelection() const { return !exact || stride || word_read; }
    void useFromOutside() {
        if (symbol)
            external = std::exchange(symbol, nullptr);
    }

    // Every bit of the signal that this reads a part of.
    SignalBits whole() const {
        auto all = *this;
        all.bits = {0, widthOf(&signal()->getType())};
        all.exact = true;
        all.word_read = {};
        all.row_mask = all.row_value = 0;
        all.column_lo = all.column_hi = 0;
        all.stride = 0;
        all.count = 1;
        all.offsets.clear();
        return all;
    }

    int64_t rowOffset(int64_t i) const { return offsets.empty() ? i * stride : offsets[i]; }

    // Keep offsets for overlapping windows. Equal first/last span alone
    // cannot distinguish a gap followed by an overlap from uniform rows.
    void useOffsets(std::vector<int64_t> nested, int64_t width) {
        const auto base = nested.front();
        bits = {bits.lo + base, bits.lo + base + width};
        count = int64_t(nested.size());
        stride = width;
        bool uniform = true;
        for (int64_t i = 0; i < count; ++i) {
            nested[i] -= base;
            uniform &= nested[i] == i * width;
        }
        if (uniform)
            nested.clear();
        offsets = std::move(nested);
    }

    // Fold even small runs so an inner column select has its own budget.
    // Enumerate only the other free address bits. For ascending arrays
    // the highest subscript of each run has the lowest packed offset.
    void foldAddresses(slang::ConstantRange declared, int64_t width, svlens::IndexMask mask) {
        const auto variable = ~mask.fixed;
        WordRead run;
        for (auto rest = variable; rest;) {
            const auto low = std::countr_zero(rest);
            const auto length = std::countr_one(rest >> low);
            if (length > run.power)
                run = {uint8_t(low), uint8_t(length)};
            rest &= ~(((uint64_t{1} << length) - 1) << low);
        }
        const auto grouped = ((uint64_t{1} << run.power) - 1) << run.shift;
        mask.fixed |= grouped;
        if (!declared.isLittleEndian())
            mask.value |= grouped;
        readWindows(declared, width, mask, 1, false);
        if (exact)
            word_read = run;
    }

    // A read selects a window with one address for all result bits. A
    // write can also shift masks and feed old bits back to the same D.
    void readWindows(slang::ConstantRange declared, int64_t width, svlens::IndexMask mask, int64_t elements,
                     bool down) {
        const int64_t size = declared.fullWidth();
        const auto freeBits = ~mask.fixed;
        const auto rows = uint64_t{1} << std::popcount(freeBits);
        const auto element = width / elements;
        if (rows > uint64_t(kMaxIndexedRows / count) || element <= 0 || width % elements ||
            element >= kAllBits / size || bits.hi - bits.lo != size * element) {
            exact = false;
            return;
        }
        std::vector<int64_t> nested;
        nested.reserve(count * rows);
        // Enumerate only the variable address bits. Widen the whole read
        // if any start would select a partially out-of-range window.
        const IndexedRead window{declared.left, declared.right, elements, element, mask.value, freeBits, down};
        exact = window.visit([&](int64_t, int64_t start) {
            if (start < 0 || start + elements > size)
                return false;
            for (int64_t i = 0; i < count; ++i)
                nested.push_back(rowOffset(i) + start * element);
            return true;
        });
        if (!exact)
            return;
        std::ranges::sort(nested);
        nested.erase(std::unique(nested.begin(), nested.end()), nested.end());
        useOffsets(std::move(nested), width);
    }

    void selectRows(slang::ConstantRange declared, int64_t width, svlens::IndexMask mask, int64_t elements = 1,
                    bool down = false) {
        const int64_t rows = declared.fullWidth() / elements;
        row_limit = rows > kMaxIndexedRows / count;
        if (rows <= 0 || row_limit || width <= 0 || width >= kAllBits / rows || declared.fullWidth() % elements ||
            bits.hi - bits.lo != rows * width) {
            exact = false;
            return;
        }
        // Consecutive dimensions can be flattened. A field or fixed
        // index between them leaves a gap after each group of rows.
        if (mask.fixed || (count > 1 && (!offsets.empty() || stride != rows * width))) {
            std::vector<int64_t> nested;
            nested.reserve(count * rows);
            // Indexed parts name the low (+:) or high (-:) declared
            // subscript. The rightmost element is always packed offset zero.
            const auto end = declared.isLittleEndian() == down ? elements - 1 : 0;
            for (int64_t i = 0; i < count; ++i) {
                for (int64_t j = 0; j < rows; ++j) {
                    const auto offset = j * elements + end;
                    if (mask.allows(declared.right + (declared.isLittleEndian() ? offset : -offset)))
                        nested.push_back(rowOffset(i) + j * width);
                }
            }
            // An unaligned window can touch two rows. Keep the full
            // dependency unless every possible start names a complete row.
            if (nested.empty() ||
                (elements > 1 && nested.size() / count != (uint64_t{1} << std::popcount(~mask.fixed)))) {
                exact = false;
                return;
            }
            useOffsets(std::move(nested), width);
            return;
        }
        count *= rows;
        stride = width;
        bits.hi = bits.lo + width;
    }

    // The emitted ranges are already shifted. Keep the dynamic-select
    // marker, but never project the other rows a second time.
    void emitRows(auto&& push) && {
        for (int64_t i = 1; i < count; ++i)
            push(SignalBits{symbol, external, shifted(bits, rowOffset(i)), exact, name, stride, 1, below, row_limit,
                            word_read, row_mask, row_value, column_lo, column_hi});
        count = 1;
        offsets.clear();
        push(std::move(*this));
    }

    // Contiguous full rows share one interval. Keep partial fields separate.
    void mergeWholeRows() {
        if (!word_read && stride && offsets.empty() && bits.hi - bits.lo == stride) {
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
    const int64_t element = widthOf(value) / static_cast<int64_t>(range.width());
    if (element <= 0)
        return std::nullopt;
    const int64_t low = range.translateIndex(selected->right);
    return BitRange{low * element, (low + selected->width()) * element};
}

bool isSelect(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    return expr.kind == EK::ElementSelect || expr.kind == EK::RangeSelect;
}

std::optional<BitRange> constantPart(const slang::ast::Expression& expr) {
    return isSelect(expr) ? selectedBits(expr, selectedBase(expr)) : std::nullopt;
}

// Read projections can fold only arrays whose writers all cover the
// same storage geometry. Ordinary interval queries still need every row.
constexpr int kStorageRead = -1;
int uniformReadDepth(const slang::ast::ValueSymbol* symbol);
const slang::ast::Expression& addressDriver(const slang::ast::Expression& address);

svlens::IndexMask addressBits(const slang::ast::Expression& index) {
    using namespace slang::ast;
    svlens::IndexSources sources{[](const Expression& expr, unsigned& offset) -> const Expression* {
        if (expr.kind == ExpressionKind::NamedValue) {
            const auto& driver = addressDriver(expr);
            return &expr == &driver ? nullptr : &driver;
        }
        if (isSelect(expr) && selectedBase(expr).type->isIntegral()) {
            if (const auto part = constantPart(expr)) {
                offset = unsigned(part->lo);
                return &selectedBase(expr);
            }
        }
        return nullptr;
    }};
    return svlens::fixedIndexBits(index, 0, &sources);
}

struct ResolvedIndex {
    const slang::ast::Expression& index;
    svlens::IndexMask known, mask;
};

ResolvedIndex resolveIndex(const slang::ast::Expression& selector, slang::ConstantRange range, bool followDriver) {
    const auto& index = followDriver ? addressDriver(selector) : selector;
    const auto known = followDriver ? addressBits(index) : svlens::fixedIndexBits(index);
    auto mask = svlens::indexMask(index, range, known);
    if (&index != &selector && index.getConstant()) {
        if (known.fixed == (uint64_t{1} << index.type->getBitWidth()) - 1 && int64_t(known.value) >= range.lower() &&
            int64_t(known.value) <= range.upper())
            mask = {UINT64_MAX, known.value};
    }
    return {index, known, mask};
}

// Each access has its own address and packed field. An unknown field
// can cover the whole word, but only at an address of this access.
struct MemoryAccess {
    svlens::IndexMask rows;
    BitRange columns;
};

std::optional<MemoryAccess> memoryAccess(const slang::ast::Expression& expr, const slang::ast::ValueSymbol& symbol,
                                         bool write = false) {
    using namespace slang::ast;
    const auto& type = symbol.getType();
    if (!type.isUnpackedArray() || !type.hasFixedRange() || !type.getArrayElementType()->isIntegral())
        return std::nullopt;
    const auto stride = widthOf(type.getArrayElementType());
    BitRange columns{0, widthOf(expr)};
    const auto* field = &expr;
    while (isSelect(*field) && selectedBase(*field).type->isIntegral()) {
        if (const auto part = constantPart(*field); part && columns.hi != kAllBits)
            columns = shifted(columns, part->lo);
        else
            columns = {};
        field = &selectedBase(*field);
    }
    const auto* row = field->as_if<ElementSelectExpression>();
    if (!row || row->value().kind != ExpressionKind::NamedValue ||
        &row->value().as<NamedValueExpression>().symbol != &symbol)
        return std::nullopt;
    const auto range = type.getFixedRange();
    svlens::IndexMask mask;
    if (write && range.lower() >= 0) {
        if (const auto index = selectedIndices(*row, row->value()))
            mask = {UINT64_MAX, uint64_t(index->left)};
        else
            mask = resolveIndex(row->selector(), range, true).mask;
    }
    if (columns.lo < 0 || columns.hi > stride || columns.empty())
        columns = {0, stride};
    return MemoryAccess{mask, columns};
}

// The signal `expr` names, through selects and packed struct members, and
// its bits; nullopt for anything else, a constant included (parameters,
// type parameters and enum values, as in collectReferencedSignals).
std::optional<SignalBits> signalBits(const slang::ast::Expression& expr, bool read = false,
                                     const slang::ast::RangeSelectExpression** window = nullptr, int uniformDepth = 0) {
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
            signal.external = &canonicalSignal(symbol);
        else
            signal.symbol = &symbol;
        if (const auto* value = modportValue(expr)) {
            auto part = signalBits(*value, read, nullptr, uniformDepth);
            if (part)
                part->useFromOutside();
            return part;
        }
        signal.bits = {0, widthOf(expr)};
        return signal;
    }
    case EK::MemberAccess: {
        const auto& access = expr.as<slang::ast::MemberAccessExpression>();
        auto signal = signalBits(access.value(), read, nullptr, uniformDepth);
        if (!signal)
            return std::nullopt;
        // A struct member is a fixed part of the struct's bits, the first one on top as in a pattern.
        // Nothing says where a member of an unpacked union is.
        const auto whole = widthOf(access.value()), part = widthOf(expr);
        if (signal->exact && access.member.kind == slang::ast::SymbolKind::Field && whole != kAllBits &&
            !access.value().type->isUnpackedUnion()) {
            const auto offset = static_cast<int64_t>(access.member.as<slang::ast::FieldSymbol>().bitOffset);
            const auto lo = signal->bits.lo + (access.value().type->isIntegral() ? offset : whole - offset - part);
            signal->bits = {lo, lo + part};
        } else {
            signal->exact = false;
        }
        return signal;
    }
    case EK::ElementSelect:
    case EK::RangeSelect: {
        const auto& value = selectedBase(expr);
        auto signal = signalBits(value, read, nullptr, uniformDepth);
        if (!signal)
            return std::nullopt;
        // Use the declared row offset even across a copy. A later field
        // read must see the same bits as a direct read of that field.
        const auto part = signal->exact ? selectedBits(expr, value) : std::nullopt;
        // A second variable select applies inside each word. Keep an
        // exact outer read separate from its small set of column windows.
        if (!part && signal->exact && uniformDepth == kStorageRead && signal->count > 1 && signal->stride &&
            signal->offsets.empty() && signal->bits.hi <= signal->stride &&
            signal->count == uniformReadDepth(signal->signal()) &&
            signal->stride * signal->count == widthOf(&signal->signal()->getType())) {
            signal->word_read = {0, WordRead::all};
            signal->count = 1;
            signal->stride = 0;
        }
        const bool memoryRead = uniformDepth == kStorageRead && expr.kind == EK::ElementSelect &&
                                (value.kind == EK::NamedValue || value.kind == EK::HierarchicalValue) &&
                                value.type->isUnpackedArray() && value.type->hasFixedRange() &&
                                value.type->getFixedRange().lower() >= 0 && expr.type->isIntegral();
        if (part) {
            if (memoryRead) {
                signal->row_mask = UINT32_MAX;
                signal->row_value = uint32_t(selectedIndices(expr, value)->left);
            }
            signal->bits = shifted(*part, signal->bits.lo);
        } else if (signal->exact && expr.kind == EK::ElementSelect && expr.type && expr.type->isIntegral() &&
                   value.type && value.type->hasFixedRange()) {
            const auto range = value.type->getFixedRange();
            const auto& selector = expr.as<slang::ast::ElementSelectExpression>().selector();
            // Discovery and pin projection must agree on reachable writers.
            // Keep the original selector for address dependencies in both.
            const bool rowRead = read && value.type->isUnpackedArray();
            const auto [index, known, mask] = resolveIndex(selector, range, rowRead);
            if (memoryRead) {
                signal->row_mask = uint32_t(mask.fixed);
                signal->row_value = uint32_t(mask.value);
            }
            const auto width = widthOf(expr);
            if (uniformDepth == kStorageRead && value.type->isUnpackedArray())
                uniformDepth = uniformReadDepth(signal->signal());
            // A uniform RAM access needs no per-row table. Do not infer
            // a full repetition from a narrow or partially fixed address.
            if (uniformDepth > kMaxIndexedRows && value.type->isUnpackedArray() &&
                range.fullWidth() == uint64_t(uniformDepth) && range.lower() == 0 && !signal->stride &&
                signal->bits.lo == 0 && width > 0 && width < kAllBits / uniformDepth &&
                signal->bits.hi == width * uniformDepth && !mask.fixed && index.type->isIntegral() &&
                !index.type->isSigned() && index.type->getBitWidth() >= std::bit_width(unsigned(range.upper())) &&
                !known.fixed) {
                if (read)
                    signal->word_read = {0, WordRead::all};
                else {
                    signal->count = uniformDepth;
                    signal->stride = width;
                }
                signal->bits.hi = width;
            } else if (read && mask.fixed && value.type->isUnpackedArray() && range.fullWidth() > kMaxIndexedRows) {
                if (uniformDepth > kMaxIndexedRows && range.fullWidth() == uint64_t(uniformDepth) && !signal->stride &&
                    signal->bits.lo == 0 && mask.fixed != UINT64_MAX)
                    signal->foldAddresses(range, width, mask);
                else
                    signal->readWindows(range, width, mask, 1, false);
            } else if (!expr.type->isScalar() || mask.fixed) {
                signal->selectRows(range, width, mask);
            } else {
                signal->exact = false;
            }
        } else if (signal->exact && expr.kind == EK::RangeSelect && expr.type && expr.type->isIntegral() &&
                   expr.type->hasFixedRange() && value.type && value.type->hasFixedRange()) {
            using namespace slang::ast;
            const auto& part = expr.as<RangeSelectExpression>();
            const auto range = value.type->getFixedRange();
            const auto mask = svlens::indexMask(part.left(), range);
            const auto count = expr.type->getFixedRange().fullWidth();
            const bool down = part.getSelectionKind() == RangeSelectionKind::IndexedDown;
            if (part.getSelectionKind() == RangeSelectionKind::Simple || !mask.fixed)
                signal->exact = false;
            else if (read && count > 1) {
                signal->readWindows(range, widthOf(expr), mask, count, down);
                if (signal->exact && window)
                    *window = &part;
            } else
                signal->selectRows(range, widthOf(expr), mask, count, down);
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
        return namedSignal(expr)->getHierarchicalPath();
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

// What the expression of a modport port reads is read under the name of the port.
void readThrough(const slang::ast::Expression& port, SignalBits& read) {
    read.useFromOutside();
    read.name = referenceName(port);
}

// A variable index selects data through a mux. Its clock can be different
// from those of the data inputs, including for nested member selects.
void collectAddressReads(const slang::ast::Expression& index, std::vector<SignalBits>& reads);
void collectIndexReads(const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    using EK = slang::ast::ExpressionKind;
    if (const auto* inside = modportValue(expr)) {
        const auto first = reads.size();
        collectIndexReads(*inside, reads);
        for (auto i = first; i < reads.size(); ++i)
            readThrough(expr, reads[i]);
    } else if (expr.kind == EK::MemberAccess) {
        collectIndexReads(expr.as<slang::ast::MemberAccessExpression>().value(), reads);
    } else if (expr.kind == EK::ElementSelect) {
        const auto& select = expr.as<slang::ast::ElementSelectExpression>();
        collectIndexReads(select.value(), reads);
        if (!select.selector().getConstant())
            collectAddressReads(select.selector(), reads);
    } else if (expr.kind == EK::RangeSelect) {
        const auto& select = expr.as<slang::ast::RangeSelectExpression>();
        collectIndexReads(select.value(), reads);
        if (!select.left().getConstant())
            collectAddressReads(select.left(), reads);
    }
}

void appendSignalReads(SignalBits signal, const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    signal.name = referenceName(expr);
    if (!signal.exact || signal.stride)
        collectIndexReads(expr, reads);
    signal.mergeWholeRows();
    std::move(signal).emitRows([&](SignalBits&& row) { reads.push_back(std::move(row)); });
}

} // namespace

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
        copies.push_back({result->bits.lo, 0, widthOf(call)});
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
                copies.push_back({src->bits.lo, dst->bits.lo, dst->bits.hi - dst->bits.lo});
            }
        }
    }
    std::ranges::sort(copies, {}, &FieldCopy::to);
    int64_t end = 0;
    for (const auto& copy : copies) {
        if (copy.to != end || copy.from < 0 || copy.width <= 0 ||
            copy.width > widthOf(*call.arguments().front()) - copy.from)
            return {};
        end += copy.width;
    }
    if (end != widthOf(call))
        return {};
    return copies;
}

namespace {
bool projectCall(const slang::ast::CallExpression& call, BitRange want, const auto& emit) {
    const auto copies = packedProjection(call);
    if (copies.empty())
        return false;
    for (const auto& copy : copies) {
        const auto part = intersect(want, {copy.to, copy.to + copy.width});
        if (!part.empty())
            emit(*call.arguments().front(), shifted(part, copy.from - copy.to), part);
    }
    return true;
}

void feedingBits(const slang::ast::Expression& expr, BitRange want, std::vector<SignalBits>& reads, bool& logic);

// Every signal `expr` reads and the bits it names.
void collectReads(const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess:
    case EK::ElementSelect:
    case EK::RangeSelect:
        if (auto signal = signalBits(expr, true)) {
            appendSignalReads(std::move(*signal), expr, reads);
        } else if (bool logic = false; modportValue(expr) || constantPart(expr)) {
            feedingBits(expr, {}, reads, logic);
        } else if (expr.kind == EK::MemberAccess)
            collectReads(expr.as<slang::ast::MemberAccessExpression>().value(), reads);
        else if (expr.kind == EK::ElementSelect) {
            const auto& select = expr.as<slang::ast::ElementSelectExpression>();
            collectReads(select.value(), reads);
            if (!select.selector().getConstant())
                collectAddressReads(select.selector(), reads);
        } else if (expr.kind == EK::RangeSelect) {
            const auto& select = expr.as<slang::ast::RangeSelectExpression>();
            collectReads(select.value(), reads);
            if (!select.left().getConstant())
                collectAddressReads(select.left(), reads);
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
    case EK::Assignment: { // `(t = a)` has the value of a
        const auto& assign = expr.as<slang::ast::AssignmentExpression>();
        if (assign.isCompound())
            collectReads(assign.left(), reads);
        collectReads(assign.right(), reads);
        return;
    }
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
        for (const auto* arg : task ? task->arguments : callReads(call))
            if (arg)
                collectReads(*arg, reads);
        // No output taskOutputReads follows reads an inout's incoming value.
        if (!task)
            for (const auto* arg : inoutReads(call))
                collectReads(*arg, reads);
        for (const auto& read : subroutineReads(call)) {
            if (task && !task->keeps(*read.expr))
                continue;
            const FixedIndices fixed(read.fixed);
            collectReads(*read.expr, reads);
        }
        return;
    }
    default:
        return;
    }
}

// The value behind a call that moves no lane: a signedness cast changes only the interpretation of a vector,
// and a getter only names its value.
const slang::ast::Expression* sameLanes(const slang::ast::CallExpression& call) {
    if (const auto& value = throughGetters(call); &value != &call && widthOf(value) == widthOf(call))
        return &value;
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

// Both replication forms store one group. A fanin query needs each
// selected input only once. A route also needs its output position.
bool projectCopies(const slang::ast::Expression& expr, BitRange want, bool routes, const auto& visit) {
    using namespace slang::ast;
    auto group = positionalOperands(expr);
    const Expression* single = nullptr;
    if (const auto* repeat = expr.as_if<ReplicationExpression>()) {
        single = &repeat->concat();
        group = {&single, 1};
    }
    const auto total = widthOf(expr);
    int64_t width = 0;
    for (const auto* part : group) {
        const auto bits = part ? widthOf(*part) : 0;
        if (bits <= 0 || bits > total - width)
            return false;
        width += bits;
    }
    if (!width || total == kAllBits || total % width)
        return false;
    if (width == 1 && want.hi - want.lo > 1) {
        visit(*group.front(), BitRange{0, 1}, true);
        return true;
    }
    // A shorter selection can straddle two copies.
    if (!routes && want.hi - want.lo >= width)
        want = {0, width};
    if ((want.hi - 1) / width - want.lo / width >= kMaxIndexedRows)
        return false;
    for (auto base = want.lo / width * width; base < want.hi; base += width) {
        auto offset = base + width;
        for (const auto* part : group) {
            offset -= widthOf(*part);
            visit(*part, shifted(want, -offset), false);
        }
    }
    return true;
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
        if (auto signal = signalBits(expr, true)) {
            if (signal->exact)
                signal->bits = intersect(shifted(want, signal->bits.lo), signal->bits);
            logic |= !signal->exact || signal->stride != 0;
            appendSignalReads(std::move(*signal), expr, reads);
            return;
        }
        if (const auto* inside = modportValue(expr)) {
            const auto first = reads.size();
            feedingBits(*inside, want, reads, logic);
            for (auto i = first; i < reads.size(); ++i)
                readThrough(expr, reads[i]);
            return;
        }
        if (const auto part = constantPart(expr)) {
            feedingBits(selectedBase(expr), shifted(want, part->lo), reads, logic);
            return;
        }
        break;
    case EK::SimpleAssignmentPattern:
    case EK::StructuredAssignmentPattern:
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
        if (const auto* arg = sameLanes(expr.as<slang::ast::CallExpression>())) {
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
        if (const auto* chosen = mux.knownSide()) {
            feedingBits(*chosen, want, reads, logic);
            return;
        }
        const auto width = widthOf(expr);
        const auto& left = mux.left();
        const auto& right = mux.right();
        if (width == kAllBits || (want.lo == 0 && want.hi == width) || widthOf(left) != width ||
            widthOf(right) != width)
            break;
        // Match the lane projected by routeReads. Each arm widens its
        // own dependencies if an operation can mix bits. Every selector
        // bit can still affect every selected lane.
        for (const auto& condition : mux.conditions)
            collectReads(*condition.expr, reads);
        feedingBits(left, want, reads, logic);
        feedingBits(right, want, reads, logic);
        logic = true;
        return;
    }
    case EK::ReplicatedAssignmentPattern:
    case EK::Replication:
        if (projectCopies(expr, want, false,
                          [&](const auto& part, BitRange input, bool) { feedingBits(part, input, reads, logic); }))
            return;
        break;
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

// What is left of `range` without `parts`.
std::vector<BitRange> without(BitRange range, std::vector<BitRange> parts) {
    std::vector<BitRange> result;
    for (const auto& part : merged(std::move(parts))) {
        if (const BitRange before{range.lo, std::min(range.hi, part.lo)}; !before.empty())
            result.push_back(before);
        range.lo = std::max(range.lo, part.hi);
    }
    if (!range.empty())
        result.push_back(range);
    return result;
}

void appendReadNames(const std::vector<SignalBits>& reads, std::vector<std::string>& names) {
    for (const auto& read : reads)
        if (!read.name.empty() && std::find(names.begin(), names.end(), read.name) == names.end())
            names.push_back(read.name);
}

// Resolve through the elaborated instance hierarchy. A binding is
// identified by its declaration, instance and bit range. An unrelated
// ancestor net with the same spelling must never short-circuit the walk.

using ScalarPath = FFEdge::ScalarPath;

// The value that casts, concatenations of one value and `?:` with a constant condition pass on
// unchanged.
const slang::ast::Expression& passedOn(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    const auto* value = &expr;
    while (true) {
        const Expression* next = nullptr;
        if (const auto* cast = value->as_if<ConversionExpression>())
            next = &cast->operand();
        else if (const auto* call = value->as_if<CallExpression>())
            next = sameLanes(*call);
        else if (const auto* mux = value->as_if<ConditionalExpression>())
            next = mux->knownSide();
        else if (const auto* copies = value->as_if<ReplicationExpression>();
                 copies && widthOf(*copies) == widthOf(copies->concat()))
            next = &copies->concat();
        else if (const auto* list = value->as_if<ConcatenationExpression>(); list && list->operands().size() == 1)
            next = list->operands()[0];
        if (!next)
            return *value;
        value = next;
    }
}

ScalarPath scalarPath(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    const auto& value = passedOn(expr);
    if (!expr.type || !value.type || widthOf(expr) != 1 || widthOf(value) != 1 ||
        expr.type->isFourState() != value.type->isFourState())
        return ScalarPath::Unknown;
    if (const auto* inside = modportValue(value))
        return scalarPath(*inside);
    if (namedSignal(value) && value.type->isScalar())
        return ScalarPath::Wire;
    const auto* op = value.as_if<UnaryExpression>();
    return op && (op->op == UnaryOperator::BitwiseNot || op->op == UnaryOperator::LogicalNot) &&
                   scalarPath(op->operand()) == ScalarPath::Wire
               ? ScalarPath::Inverter
               : ScalarPath::Unknown;
}

// Whether `expr` is all of one signal, unchanged.
bool isWholeSignal(const slang::ast::Expression& expr) {
    const auto& value = expr.unwrapImplicitConversions();
    const auto* inside = modportValue(value);
    return inside ? isWholeSignal(*inside) : namedSignal(value) != nullptr;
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
    slang::SourceLocation binding;
    ScalarPath scalar = ScalarPath::Unknown;
    BitRange target;          // the bits of the net it drives
    int64_t base = 0;         // for a modport concatenation, the net bit at port offset zero
    bool exact = true;        // false: a dynamic index picks which of `target`
    int64_t offset = 0;       // where `target` starts in the value driven (an LHS concatenation splits one)
    int64_t width = kAllBits; // the width of the part of the LHS driving `target`
    bool logic = false;       // a compound assignment (`x |= y`) computes its value
    bool shared = false;      // a plain always block writes it on a condition: a flop can write it as well
    const slang::ast::Expression* target_expr = nullptr; // a dynamic write: its index controls
    const slang::ast::Expression* value = nullptr;       // an assign: the value it writes
    // The instance that has `value`, `child` and `flop_path`, if another one declares the net: the
    // net of an interface or of a port expression. `flop_path` is then the full path of the flop.
    const slang::ast::InstanceSymbol* writer = nullptr;
    const slang::ast::InstanceSymbol* child = nullptr;   // a child output: the child,
    const slang::ast::ValueSymbol* port = nullptr;       // the port's net or variable inside it,
    std::string child_path;                              // and the child's path below the instance
    bool both_ways = false;                              // an inout port, which the child may only read
    // A clocked write in a generate block to a variable declared outside it:
    // the flop's path below the instance (the writing scope, then the name).
    std::string flop_path;
    const slang::ast::ProceduralBlockSymbol* flop_block = nullptr; // the block that writes it
    std::vector<const slang::ast::Expression*> guards;
    const slang::ast::Statement* block = nullptr;
    const slang::ast::Statement* choice = nullptr;
    const slang::ast::Statement* arm = nullptr;
    bool loop = false;
    bool unconditional = false;
    bool continuous = false;
    std::vector<FixedIndex> indices;
};

// A net's drivers by their lowest bit, and the highest bit any of them up to
// each place reaches: a read of a few bits of a net that a generate loop
// writes bit by bit finds its drivers without scanning every entry's.
struct DriverIndex {
    std::vector<uint32_t> order; // positions in the net's driver list
    std::vector<int64_t> reach;
};

// What an instance does to a signal of another one, by a path. That can come after the signal in
// elaboration order, so addWrittenDrivers() passes it on before any receiver uses these facts.
struct DriverInventory {
    std::vector<const slang::ast::InstanceSymbol*> pending;
    std::unordered_set<const slang::ast::ValueSymbol*> opaque;                       // as InstanceFacts::opaque
    std::unordered_map<const slang::ast::ValueSymbol*, std::vector<Driver>> written; // Driver::writer is set
};

// A read inside always_comb can see a different value from an output
// read after the block. Keep the intervening signal in the path.
struct ReachingStores {
    const slang::ast::Statement* block;
    std::vector<const slang::ast::Expression*> values;
    bool sliced = false;
};

// Facts about one instance that do not depend on its hierarchical path.
struct InstanceFacts {
    const slang::ast::InstanceSymbol* inst = nullptr;
    DriverInventory* inventory = nullptr;
    std::map<std::pair<const slang::ast::Expression*, const slang::ast::ValueSymbol*>, ReachingStores> local_reads;
    // A bidirectional or opaque terminal can drive an alias or expose a stage.
    std::unordered_set<const slang::ast::ValueSymbol*> opaque;
    std::unordered_map<const slang::ast::ValueSymbol*, std::vector<BitRange>> aliased_bits;
    std::unordered_map<const slang::ast::Symbol*, std::vector<Driver>> drivers;
    std::unordered_map<const slang::ast::Symbol*, DriverIndex> driver_index;
    // Input port (its net or variable) -> its connection in the instantiating scope.
    std::unordered_map<const slang::ast::Symbol*, const slang::ast::Expression*> inputs;
    std::unordered_map<const slang::ast::Symbol*, const slang::ast::Expression*> inouts; // likewise
    // The body and its generate blocks -> path below the instance, and back.
    std::unordered_map<const slang::ast::Scope*, std::string> scope_paths;
};
using InstanceFactsCache = std::unordered_map<const slang::ast::InstanceSymbol*, InstanceFacts>;

// The instance being walked and the one instantiating it.
struct InstanceFrame {
    const slang::ast::InstanceSymbol& inst;
    std::string path;
    const InstanceFrame* parent = nullptr;
};

struct Projection {
    BitRange output{};
    bool positional = false;
    bool control = false;
    std::string_view operation{};
    bool inactive = false;
    bool splitRows = false;
    bool logic = false; // of a variable of the block: it passes through logic, see logicParts()
    bool mux = false;   // of a variable of the block: one of several values that it can have
    bool guard = false; // of a variable of the block: read by an if, a case or an index, not in the value
    bool broadcast = false;
    const slang::ast::RangeSelectExpression* indexed_read = nullptr;
    const slang::ast::ValueSymbol* write_guard = nullptr;
    bool operator==(const Projection&) const = default;
};

using ReadSink = std::function<void(SignalBits, Projection)>;
void routeReads(const slang::ast::Expression& expr, BitRange want, Projection via, const ReadSink& push);

// Records that `lhs` takes the bits of what `source` drives from `offset`
// up, splitting an LHS concatenation, pattern or stream into its operands.
void addDriver(const slang::ast::Expression& lhs, int64_t offset, const Driver& source, InstanceFacts& facts) {
    if (const auto [operands, ordered] = targetList(lhs); !operands.empty()) {
        auto unsized = [](const auto* operand) { return !operand || widthOf(*operand) == kAllBits; };
        const bool sized = ordered && std::none_of(operands.begin(), operands.end(), unsized);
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
                // Without every width, or in a stream, the split is unknown:
                // each operand may take any bit of the value.
                Driver anywhere = source;
                anywhere.exact = false;
                addDriver(*operand, 0, anywhere, facts);
            }
        }
        return;
    }
    Driver driver = source;
    driver.offset = offset;
    driver.width = source.exact ? widthOf(lhs) : kAllBits;
    auto target = signalBits(lhs);
    if (!target) {
        // A modport port that is a concatenation stands for several signals of the interface.
        const auto& port = isSelect(lhs) ? selectedBase(lhs) : lhs;
        if (!modportValue(port) || !facts.inventory)
            return;
        if (!driver.writer)
            driver.writer = facts.inst;
        const auto part = constantPart(lhs);
        if (isSelect(lhs) && !part) {
            driver.exact = false;
            driver.target_expr = &lhs;
            driver.logic = true;
        }
        const auto bits = part.value_or(BitRange{0, widthOf(port)});
        routeReads(port, bits, {bits, true}, [&](const SignalBits& signal, const Projection& via) {
            driver.target = signal.bits;
            driver.base = signal.bits.lo - via.output.lo; // a flop has the bits of the port
            if (driver.exact)
                driver.offset = offset + via.output.lo - bits.lo;
            facts.inventory->written[signal.external].push_back(driver);
        });
        return;
    }
    if (!(target->symbol || facts.inventory))
        return;
    if (!target->symbol && !driver.writer)
        driver.writer = facts.inst;
    auto& drivers = target->symbol ? facts.drivers[target->symbol] : facts.inventory->written[target->external];
    driver.exact = source.exact && target->exact;
    if (!target->exact || target->stride) {
        driver.target_expr = &lhs;
        driver.logic = true;
    }
    // Only FF writes have no operand bits to project back to each row.
    if (!driver.flop_path.empty())
        target->mergeWholeRows();
    for (int64_t i = 0; i < target->count; ++i) {
        // startOf() removes the gaps between this FF's parts. Removing
        // the row offset too would alias the same column of every word.
        driver.target = shifted(target->bits, target->rowOffset(i));
        drivers.push_back(driver);
    }
}

class DriverCollector : public slang::ast::ASTVisitor<DriverCollector, true, true> {
public:
    DriverCollector(InstanceFacts& facts, bool delayed) : facts_(facts), delayed_(delayed) {}

    void handle(const slang::ast::AssignmentExpression& assign) {
        Driver source;
        source.value = &assign.right();
        source.logic = assign.isCompound();
        source.continuous = !delayed_ && !source.logic && !assign.timingControl;
        if (source.continuous && namedSignal(assign.left()))
            source.scalar = scalarPath(assign.right());
        addDriver(assign.left(), 0, source, facts_);
    }

private:
    InstanceFacts& facts_;
    bool delayed_;
};

using LoopPasses = std::vector<std::vector<FixedIndex>>;

enum class LoopTarget { Driver, Capture, Storage };

// Keep a write to dst[i] paired with the reads for that same iteration.
// Never install a prefix if the loop runs past the projection budget.
LoopPasses loopBindings(const AssignInfo& write, const slang::ast::Expression& value, LoopTarget use,
                        TraceGap* gap = nullptr, int uniformDepth = 0, bool crosses = false) {
    const bool capture = use != LoopTarget::Driver;
    using namespace slang::ast;
    if (write.path.empty() || write.skippable || write.target != &write.assignment->left() ||
        write.assignment->isLValueArg())
        return {};
    const auto step = std::ranges::find_if(write.path, [](const BlockStep& s) { return !s.arm; });
    if (step == write.path.end())
        return {};
    // A packed shift can span several synchronizer stages. Keep those
    // copies together unless there is a capture condition inside the loop.
    // shortcut: a plain loop that reorders the bits of a second stage, or reads only some of them, gets a false
    // VIOLATION. Following it, too, needs a check for cells without a model that read the first stage.
    if (use == LoopTarget::Capture && !crosses && !write.fixed_case && step == write.path.begin())
        return {};
    const auto* loop = step->statement->as_if<ForLoopStatement>();
    if (!loop || loop->loopVars.size() != 1 || !loop->initializers.empty() || !loop->stopExpr ||
        loop->steps.size() != 1)
        return {};
    if (std::ranges::count_if(write.path, [](const BlockStep& step) { return !step.arm; }) != 1)
        return {};
    const auto* var = loop->loopVars.front();
    if (!var->getInitializer())
        return {};
    auto indices = indicesOf(*write.target);
    const auto targetIndices = indices.size();
    const bool outerGuard = !capture && step + 1 != write.path.end();
    // Keep priority grants of a packed request together. The memory
    // write check removes read-only rows using their shared write bit.
    if (indices.empty() && (capture || outerGuard || widthOf(*write.target) != 1))
        return {};

    // Header evaluation is valid only if the body leaves the counter alone.
    bool unsafe = false;
    loop->body.visit(makeVisitor(
        [&](auto& v, const AssignmentExpression& a) {
            if (const auto* root = writtenVariable(a.left()); !root || root == var)
                unsafe = true;
            v.visitDefault(a);
        },
        [&](auto& v, const UnaryExpression& e) {
            unsafe |= OpInfo::isLValue(e.op);
            v.visitDefault(e);
        },
        [&](auto&, const CallExpression&) { unsafe = true; }));
    if (unsafe)
        return {};
    // A scalar accumulator can read a subset of an array in its guard
    // even though the destination itself has no subscript.
    auto gather = makeVisitor(
        [&](auto& v, const ElementSelectExpression& e) {
            if (!e.selector().getConstant())
                indices.push_back(&e.selector());
            v.visitDefault(e);
        },
        [&](auto& v, const RangeSelectExpression& e) {
            for (const auto* bound : {&e.left(), &e.right()})
                if (!bound->getConstant())
                    indices.push_back(bound);
            v.visitDefault(e);
        });
    value.visit(gather);
    for (const auto* guard : write.guards)
        guard->visit(gather);
    if (indices.empty())
        return {};
    EvalContext eval(*var);
    eval.pushEmptyFrame();
    auto init = var->getInitializer()->eval(eval);
    if (!init)
        return {};
    eval.createLocal(var, std::move(init));
    auto capped = [&](uint8_t issue) -> LoopPasses {
        if (use == LoopTarget::Storage && gap)
            gap->merge({issue, write.target->sourceRange.start()});
        return {};
    };
    LoopPasses passes;
    size_t rows = 0;
    for (;;) {
        const auto more = loop->stopExpr->eval(eval);
        if (!more)
            return {};
        if (more.isFalse())
            break;
        if (!more.isTrue())
            return {};
        if (passes.size() == TraceGap::maxIterations)
            return capped(TraceGap::storageIterations);
        if (indices.size() > TraceGap::maxBindings / (passes.size() + 1))
            return capped(TraceGap::storageBindings);
        auto& pass = passes.emplace_back();
        size_t dynamic = 0;
        for (size_t i = 0; i < indices.size(); ++i) {
            const auto* expr = indices[i];
            const auto number = expr->eval(eval);
            const auto index = number.isInteger() ? number.integer().as<int32_t>() : std::nullopt;
            if (!index) {
                // word[slot][8*i +: 8] has a fixed column in each pass even
                // when slot is a signal. Keep that index as a live control.
                if (i >= targetIndices)
                    return {};
                ++dynamic;
                continue;
            }
            pass.emplace_back(expr, *index);
        }
        if ((outerGuard || dynamic) && dynamic == targetIndices)
            return {};
        const FixedIndices scope(pass);
        const auto target = signalBits(*write.target, false, nullptr, uniformDepth);
        // Keep the storage identity. Only expand writes whose dynamic
        // row selection survives binding the column to this iteration.
        if (target && target->row_limit)
            return capped(TraceGap::storageRows);
        if (!target || !target->exact || (use == LoopTarget::Storage && !target->stride) ||
            !loop->steps.front()->eval(eval))
            return {};
        // Memory writes share one set of indices across all candidate rows.
        // addDriver copies them into each driver and needs the product bound.
        rows += target->count > kMaxIndexedRows ? 1 : target->count;
        if (use == LoopTarget::Storage) {
            if (rows > TraceGap::maxProjections)
                return capped(TraceGap::storageProjections);
        } else if (indices.size() > TraceGap::maxBindings / rows) {
            return {};
        }
    }
    return passes;
}

bool addLoopDrivers(const AssignInfo& write, Driver& source, InstanceFacts& facts) {
    auto passes = loopBindings(write, *source.value, LoopTarget::Driver);
    // loopBindings has proved these iterations execute and ruled out
    // early exits. A pass without another guard drives its lane now.
    if (!passes.empty())
        source.unconditional = write.path.size() == 1 && write.guards.empty() && !write.assignment->timingControl;
    for (auto& pass : passes) {
        source.indices = std::move(pass);
        const FixedIndices scope(source.indices);
        addDriver(*write.target, 0, source, facts);
    }
    return !passes.empty();
}

// How many branches an if or a case has, unless it can pass without taking one.
std::optional<size_t> branchCount(const slang::ast::Statement& choice) {
    using namespace slang::ast;
    if (const auto* test = choice.as_if<ConditionalStatement>(); test && test->ifFalse)
        return 2;
    if (const auto* select = choice.as_if<CaseStatement>(); select && select->defaultCase)
        return select->items.size() + 1;
    return std::nullopt;
}

// Scan a block backwards. An outer arm is covered only when every
// branch of the nested choice writes the whole value.
struct WrittenArms {
    std::unordered_map<const slang::ast::Statement*, std::unordered_set<const slang::ast::Statement*>> filled;

    bool covers(const AssignInfo& write) const {
        return std::ranges::any_of(write.path, [&](const BlockStep& step) {
            const auto it = filled.find(step.statement);
            return it != filled.end() && it->second.contains(step.arm);
        });
    }

    bool add(const AssignInfo& write, std::span<const BlockStep> at) {
        for (const auto& step : write.path) {
            if (std::ranges::find(at, step) != at.end())
                return true;
            auto& arms = filled[step.statement];
            arms.insert(step.arm);
            if (arms.size() != branchCount(*step.statement))
                return false;
        }
        return true;
    }
};

// Keep only stores that can reach this read in the current execution.
// Without a complete earlier store a latch could still supply the value.
void recordLocalReads(const slang::ast::Statement& block, const std::vector<AssignInfo>& writes, InstanceFacts& facts) {
    using namespace slang::ast;
    std::unordered_map<const ValueSymbol*, std::vector<const AssignInfo*>> stores;
    for (const auto& write : writes)
        if (const auto* symbol = writtenVariable(*write.target))
            stores[symbol].push_back(&write);
    std::erase_if(stores, [](const auto& entry) {
        if (entry.second.size() < 2)
            return true;
        return std::ranges::any_of(entry.second, [&](const AssignInfo* w) {
            const auto& assignment = *w->assignment;
            if (w->in_loop || w->body_guards || w->skippable || assignment.isNonBlocking() || assignment.isCompound() ||
                assignment.isLValueArg() || assignment.timingControl)
                return true;
            if (namedSignal(assignment.left()) == entry.first)
                return false;
            // Keep a single, bounded target per assignment. A concatenated
            // LHS can write several slices with a shared RHS expression.
            if (w->target != &assignment.left())
                return true;
            const auto part = signalBits(*w->target);
            return !part || !part->exact || part->symbol != entry.first;
        });
    });
    if (stores.empty())
        return;
    std::unordered_set<const Statement*> entered;
    // Bound the total number of candidate stores inspected per block.
    size_t remaining = 32768;
    auto record = [&](const Expression* expr, const ValueSymbol* symbol, const BlockRead* at,
                      const AssignInfo* before) {
        const auto found = stores.find(symbol);
        if (found == stores.end() || facts.local_reads.contains({expr, symbol}))
            return;
        const auto& candidates = found->second;
        if (candidates.size() > remaining) {
            remaining = 0;
            return;
        }
        remaining -= candidates.size();
        ReachingStores live{&block, {}};
        WrittenArms assigned;
        for (const auto* prior : std::views::reverse(candidates)) {
            if ((before && prior >= before) || (at && reaches(*prior, *at) == Reach::None) || assigned.covers(*prior))
                continue;
            live.values.push_back(&prior->assignment->right());
            // A slice cannot establish a complete initialization. Record
            // the read position now and apply fixed overwrites per bit later.
            if (namedSignal(*prior->target) != symbol) {
                live.sliced = true;
                continue;
            }
            if (assigned.add(*prior, at ? at->path : std::span<const BlockStep>{})) {
                if (live.sliced || live.values.size() < candidates.size())
                    facts.local_reads.emplace(std::pair{expr, symbol}, std::move(live));
                return;
            }
        }
    };
    auto remember = [&](const BlockRead& at, const AssignInfo& before) {
        for (const auto* expr : at.expressions) {
            std::vector<SignalBits> reads;
            collectReads(*expr, reads);
            for (const auto& read : reads)
                record(expr, read.symbol, &at, &before);
        }
    };
    for (const auto& write : writes) {
        if (!remaining)
            break;
        // A guard runs once, before any write inside the selected branch.
        for (size_t i = 0; i < write.path.size(); ++i)
            if (entered.insert(write.path[i].statement).second && !write.in_loop)
                remember(conditionsOf(write, i), write);
        if (!write.in_loop && !write.assignment->isLValueArg())
            remember(readBy(write), write);
    }
    // Use source order near the work limit. A null expression is a read at block exit.
    for (const auto& write : writes) {
        if (!remaining)
            break;
        const auto* symbol = writtenVariable(*write.target);
        const auto it = stores.find(symbol);
        if (it != stores.end() && it->second.back() == &write)
            record(nullptr, symbol, nullptr, nullptr);
    }
}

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
                    facts.inventory->opaque.insert(&canonicalSignal(ref.symbol));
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
    // Each of `from` drives each of `to`, except itself. An element of an array with several
    // dimensions is not `exact`: slang can give it the bits of another one.
    auto join = [&](const auto& to, const auto& from, bool logic, bool exact = true) {
        auto net = [&](const slang::ast::Expression& pin) -> const slang::ast::Expression& {
            const auto* assign = pin.as_if<slang::ast::AssignmentExpression>();
            const auto* part = assign ? &assign->left() : &pin;
            while (!exact && !part->syntax && isSelect(*part))
                part = &selectedBase(*part);
            return *part;
        };
        for (const auto* target : to)
            for (const auto* value : from)
                if (target != value) {
                    Driver source;
                    source.value = &net(*value);
                    source.logic = logic;
                    source.exact = exact;
                    addDriver(net(*target), 0, source, facts);
                }
    };
    facts.scope_paths.emplace(&scope, rel_path);
    for (const auto& member : instanceMembers(scope)) {
        switch (member.kind) {
        case SK::NetAlias: {
            const auto pins = member.as<slang::ast::NetAliasSymbol>().getNetReferences();
            for (const auto* pin : pins)
                bidirectional(pin);
            join(pins, pins, false);
            break;
        }
        case SK::PrimitiveInstance: {
            const auto& gate = member.as<slang::ast::PrimitiveInstanceSymbol>();
            std::vector<const slang::ast::Expression*> outputs, inputs;
            for (const auto* pin : gate.getPortConnections()) {
                opaque(pin);
                if (pin)
                    (pin->kind == slang::ast::ExpressionKind::Assignment ? outputs : inputs).push_back(pin);
            }
            const bool exact = gate.arrayPath.size() < 2;
            join(outputs, inputs, gate.primitiveType.name != "buf", exact);
            if (gate.primitiveType.primitiveKind == slang::ast::PrimitiveSymbol::BiDiSwitch)
                join(outputs, outputs, false, exact);
            break;
        }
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
                driver.continuous = !net.getDelay();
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
                if (block.procedureKind == PK::AlwaysComb && writes.size() > 1)
                    recordLocalReads(body, writes, facts);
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
                        source.unconditional = write.path.empty() && write.guards.empty() && !write.skippable &&
                                               !write.in_loop && !write.assignment->isLValueArg() &&
                                               !write.assignment->timingControl;
                    }
                    source.logic = write.assignment->isCompound() || !source.guards.empty();
                    source.shared = block.procedureKind == PK::Always && !source.guards.empty();
                    if (source.block && addLoopDrivers(write, source, facts))
                        continue;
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
                    driver.flop_path = registerPath(rel_path, write.lhs_name, *write.target) +
                                       writers.suffix(write.lhs_name, *write.target, dynamic);
                    driver.flop_block = &block;
                    driver.scalar = ScalarPath::Wire;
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
                const auto* expr = connectionOf(child, *conn);
                if (port.direction == slang::ast::ArgumentDirection::InOut ||
                    port.direction == slang::ast::ArgumentDirection::Ref)
                    bidirectional(expr);
                source.both_ways = port.direction == slang::ast::ArgumentDirection::InOut;
                if ((port.direction != slang::ast::ArgumentDirection::Out && !source.both_ways) || !expr ||
                    expr->kind != slang::ast::ExpressionKind::Assignment)
                    continue;
                // slang models an output connection as `net = port`.
                const auto& lhs = expr->as<slang::ast::AssignmentExpression>().left();
                if (const auto* value = port.getInternalExpr()) {
                    // As in `output .w(s[0])`. The port can have the whole of s as its symbol.
                    Driver part;
                    part.value = value;
                    part.writer = &child;
                    if (!source.both_ways)
                        addDriver(lhs, 0, part, facts);
                } else if (port.internalSymbol && slang::ast::ValueSymbol::isKind(port.internalSymbol->kind)) {
                    source.port = &port.internalSymbol->as<slang::ast::ValueSymbol>();
                    source.binding = lhs.sourceRange.start();
                    source.scalar = scalarPath(lhs);
                    addDriver(lhs, 0, source, facts);
                }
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

// A flop that a loop or a dynamic index writes seems to drive every entry of its array.
// An entry that an assign, a child or another always_ff block drives as well cannot be one of them.
void separateFlops(std::vector<Driver>& drivers) {
    std::vector<std::pair<BitRange, const slang::ast::ProceduralBlockSymbol*>> others;
    for (const auto& d : drivers)
        if (!d.target_expr && !d.shared &&
            (d.flop_path.empty() || d.flop_block->procedureKind == slang::ast::ProceduralBlockKind::AlwaysFF))
            others.emplace_back(d.target, d.flop_block);
    if (others.empty())
        return;
    std::ranges::sort(others, {}, [](const auto& other) { return other.first.lo; });
    for (size_t i = 0, count = drivers.size(); i < count; ++i) {
        if (drivers[i].flop_path.empty() || !drivers[i].target_expr)
            continue;
        for (const auto& [other, block] : others) {
            if (block == drivers[i].flop_block || intersect(drivers[i].target, other).empty())
                continue;
            if (drivers[i].target.lo < other.lo) {
                auto before = drivers[i];
                before.target.hi = other.lo;
                drivers.push_back(std::move(before));
            }
            drivers[i].target.lo = other.hi;
        }
    }
}

void indexDrivers(InstanceFacts& facts) {
    for (auto& [symbol, drivers] : facts.drivers) {
        separateFlops(drivers);
        auto& index = facts.driver_index[symbol];
        index.order.resize(drivers.size());
        std::iota(index.order.begin(), index.order.end(), 0u);
        std::ranges::stable_sort(index.order, {}, [&](uint32_t i) { return drivers[i].target.lo; });
        int64_t reach = std::numeric_limits<int64_t>::min();
        for (const auto i : index.order)
            index.reach.push_back(reach = std::max(reach, drivers[i].target.hi));
    }
}

// With an inventory, the drivers of other instances are still to come: addWrittenDrivers.
InstanceFacts collectInstanceFacts(const slang::ast::InstanceSymbol& inst, DriverInventory* inventory = nullptr) {
    InstanceFacts facts;
    facts.inst = &inst;
    facts.inventory = inventory;
    for (const auto* conn : inst.getPortConnections()) {
        if (!conn || conn->port.kind != slang::ast::SymbolKind::Port)
            continue;
        const auto& port = conn->port.as<slang::ast::PortSymbol>();
        const auto* expr = connectionOf(inst, *conn);
        const bool both_ways = port.direction == slang::ast::ArgumentDirection::InOut;
        if (both_ways && expr) {
            const auto* net = expr->as_if<slang::ast::AssignmentExpression>();
            expr = net ? &net->left() : nullptr;
        }
        if (!expr || (port.direction != slang::ast::ArgumentDirection::In && !both_ways))
            continue;
        if (const auto* part = port.getInternalExpr()) { // as in `input .w(s[0])`
            Driver source;
            source.value = expr;
            source.writer = inst.getParentScope()->getContainingInstance()->parentInstance;
            addDriver(*part, 0, source, facts);
        } else if (port.internalSymbol)
            (both_ways ? facts.inouts : facts.inputs).emplace(port.internalSymbol, expr);
    }
    collectScopeFacts(inst.body, "", facts);
    if (!inventory)
        indexDrivers(facts);
    return facts;
}

// The instance that declares `symbol`, null for a package.
const slang::ast::InstanceSymbol* ownerOf(const slang::ast::ValueSymbol& symbol) {
    const auto* scope = symbol.getParentScope();
    const auto* body = scope ? scope->getContainingInstance() : nullptr;
    return body ? body->parentInstance : nullptr;
}

// Gives each instance the drivers and terminals that others have for its nets and variables, by a path.
void addWrittenDrivers(DriverInventory& inventory, InstanceFactsCache& cache) {
    for (auto& [symbol, drivers] : inventory.written) {
        const auto it = cache.find(ownerOf(*symbol));
        if (it == cache.end())
            continue;
        auto& known = it->second.drivers[symbol];
        known.insert(known.end(), std::make_move_iterator(drivers.begin()), std::make_move_iterator(drivers.end()));
    }
    inventory.written.clear();
    for (const auto* symbol : inventory.opaque)
        if (const auto it = cache.find(ownerOf(*symbol)); it != cache.end())
            it->second.opaque.insert(symbol);
    for (auto& [_, facts] : cache)
        indexDrivers(facts);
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

std::optional<uint8_t> literalBit(const slang::ast::Expression& expr, int64_t bit) {
    using namespace slang::ast;
    if (bit < 0 || bit >= widthOf(expr))
        return std::nullopt;
    if (const auto* fixed = expr.getConstant(); fixed && fixed->isInteger())
        return fixed->integer()[int32_t(bit)].value;
    if (const auto* lit = expr.as_if<IntegerLiteral>())
        return lit->getValue()[int32_t(bit)].value;
    if (const auto* lit = expr.as_if<UnbasedUnsizedIntegerLiteral>())
        return lit->getLiteralValue().value;
    return std::nullopt;
}

// A selected row cannot change a padding bit already set to the same
// constant. Even a conditional intervening store ends that proof.
std::vector<BitRange> fixedPadding(const Driver& write, BitRange target, std::span<const Driver* const> prior) {
    std::vector<BitRange> fixed;
    if (!write.target_expr || !write.block || !write.exact || write.writer || write.loop || prior.empty() ||
        prior.size() > kMaxIndexedRows || !write.value || widthOf(*write.value) > 32)
        return fixed;
    const auto bits = svlens::fixedIndexBits(*write.value);
    if (!bits.fixed)
        return fixed;
    for (auto i = target.lo; i < target.hi; ++i) {
        const auto bit = i - write.target.lo + write.offset;
        if (bit < 0 || bit >= 32 || !(bits.fixed & (uint64_t{1} << bit)))
            continue;
        for (const auto* d : std::views::reverse(prior)) {
            if (i < d->target.lo || i >= d->target.hi)
                continue;
            if (d->block == write.block && d->unconditional && !d->target_expr && d->exact && d->value &&
                literalBit(*d->value, i - d->target.lo + d->offset) == ((bits.value >> bit) & 1)) {
                if (fixed.empty() || fixed.back().hi != i)
                    fixed.push_back({i, i + 1});
                else
                    fixed.back().hi = i + 1;
            }
            break;
        }
    }
    return fixed;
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
    bool inactive = false;
    bool broadcast = false;
    bool repeated : 1 = false;
    bool logic : 1 = false, guard : 1 = false; // as in Projection
    enum class Loss : uint8_t { None, SameSource, Mixed };
    Loss loss : 2 = Loss::None;
    bool refine : 1 = false;
    WordRead word_read;
    std::string_view operation;
    LogicPaths::Id path = 0;
    LogicPaths::Id fork = 0;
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
bool computedValue(const slang::ast::Expression& expr);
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
    if (auto signal = signalBits(expr, true, &via.indexed_read, kStorageRead)) {
        signal->name = referenceName(expr);
        if (signal->exact)
            signal->bits = intersect(shifted(want, signal->bits.lo), signal->bits);
        else if (signal->symbol && isSelect(expr) && selectedBase(expr).type->isIntegral()) {
            if (const auto part = memoryAccess(expr, *signal->symbol); part && part->columns.hi <= UINT32_MAX) {
                signal->column_lo = uint32_t(part->columns.lo);
                signal->column_hi = uint32_t(part->columns.hi);
            }
        }
        if (signal->uncertainSelection()) {
            std::vector<SignalBits> indices;
            collectIndexReads(expr, indices);
            Projection address{via.output, false, true, "index", via.inactive};
            address.indexed_read = via.indexed_read;
            for (auto& index : indices)
                push(std::move(index), address);
            via.positional &= signal->exact;
            // A full selected word still maps column j to output j. Merging
            // the candidate rows here would connect every column to every D.
            if (!via.splitRows && (!via.positional || signal->stride <= 1)) {
                const auto rows = signal->count;
                signal->mergeWholeRows();
                via.positional &= signal->count == rows; // every row goes to the same bits
            }
        }
        std::move(*signal).emitRows([&](SignalBits&& row) { push(std::move(row), via); });
        return;
    }
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
        if (const auto* inside = modportValue(expr)) {
            routeReads(*inside, want, via, [&](SignalBits read, Projection part) {
                readThrough(expr, read);
                push(std::move(read), part);
            });
            return;
        }
        break;
    case EK::ElementSelect:
    case EK::RangeSelect:
        if (const auto part = constantPart(expr)) {
            routeReads(selectedBase(expr), shifted(want, part->lo), via, push);
            return;
        }
        {
            // A runtime index into a value that is not a signal, such as a
            // concatenation bound to a task word. Any lane can be read.
            const auto* bit = expr.as_if<ElementSelectExpression>();
            const auto* slice = expr.as_if<RangeSelectExpression>();
            std::vector<SignalBits> address;
            if (const auto& index = bit ? bit->selector() : slice->left(); !index.getConstant())
                collectAddressReads(index, address);
            for (auto& read : address)
                push(std::move(read), {via.output, false, true, "index", via.inactive});
            via.positional = false;
            via.logic |= computedValue(expr);
            routeReads(bit ? bit->value() : slice->value(), {}, via, push);
            return;
        }
    case EK::Call:
        if (const auto* arg = sameLanes(expr.as<CallExpression>())) {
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
            routeReads(*c.expr, {}, {via.output, false, true, "?:", via.inactive}, push);
        via.operation = "?:";
        routeReads(mux.left(), want, via, push);
        routeReads(mux.right(), want, via, push);
        return;
    }
    case EK::BinaryOp: {
        const auto& op = expr.as<BinaryExpression>();
        // A shift by a constant only moves bits, as a concatenation does.
        if (shiftInputs(op, want, [&](BitRange input, BitRange output, bool positional) {
                auto part = via;
                if (via.positional)
                    part.output = shifted(output, via.output.lo - want.lo);
                part.positional &= positional;
                routeReads(op.left(), input, part, push);
            }))
            return;
        via.logic = true;
        if (via.operation.empty())
            via.operation = OpInfo::getText(op.op);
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
        via.logic = true;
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
            if (via.positional) {
                via.output.lo += std::max<int64_t>(0, width - want.lo);
                // Only the sign bit feeds the padding. A slice of that
                // padding can select one copy or a repeated range.
                via.positional = via.output.hi == via.output.lo + 1;
                via.broadcast = !via.positional && !via.control && !via.logic;
            }
            routeReads(value, {width - 1, width}, via, push);
        }
        return;
    }
    case EK::ReplicatedAssignmentPattern:
    case EK::Replication:
        if (projectCopies(expr, want, true, [&](const auto& part, BitRange input, bool broadcast) {
                auto copy = via;
                if (broadcast) {
                    copy.broadcast = via.positional && !via.control && !via.logic;
                    copy.positional = false;
                }
                routeReads(part, input, copy, push);
            }))
            return;
        break;
    default:
        break;
    }
    std::vector<SignalBits> reads;
    collectReads(expr, reads);
    via.positional = false;
    via.logic |= computedValue(expr);
    for (auto& read : reads)
        push(std::move(read), via);
}

// The selector feeds control pins even when its expression is just a wire.
// Use the same projection as for data so a truncated or masked address
// bit cannot create a control path in either graph traversal.
void collectAddressReads(const slang::ast::Expression& index, std::vector<SignalBits>& reads) {
    routeReads(index, {}, {}, [&](SignalBits read, Projection via) {
        if (!via.inactive)
            reads.push_back(std::move(read));
    });
}

// The parts of a value that are logic, as they would be on a wire: an operator, or a function
// that does more than return signals or selects of them (module signals, or arguments that are
// no logic themselves). A mux is one of them only with `muxes`, for a value that a variable
// holds: a register that reads the mux itself names all of its inputs.
void logicParts(const slang::ast::Expression& expr, std::vector<const slang::ast::Expression*>& parts,
                bool muxes = false, int depth = 0) {
    using namespace slang::ast;
    using EK = ExpressionKind;
    const auto& value = passedOn(expr);
    if (const auto* port = targetSignal(value); port && port->kind == SymbolKind::ModportPort) {
        // Its reads have the name of the port, as if it were a net.
        const auto* inside = port->as<ModportPortSymbol>().explicitConnection;
        const auto signal = inside ? signalBits(*inside) : std::nullopt;
        if (!signal || !signal->exact || signal->stride) {
            std::vector<SignalBits> reads;
            bool logic = false;
            feedingBits(value, {}, reads, logic);
            if (logic)
                parts.push_back(&value);
            return;
        }
    }
    switch (value.kind) {
    case EK::SimpleAssignmentPattern:
    case EK::StructuredAssignmentPattern:
    case EK::ReplicatedAssignmentPattern:
    case EK::Concatenation:
        for (const auto* operand : positionalOperands(value))
            if (operand)
                logicParts(*operand, parts, muxes, depth);
        return;
    case EK::Streaming:
        for (const auto& stream : value.as<StreamingConcatenationExpression>().streams())
            logicParts(*stream.operand, parts, muxes, depth);
        return;
    case EK::Replication:
        logicParts(value.as<ReplicationExpression>().concat(), parts, muxes, depth);
        return;
    case EK::ConditionalOp:
        if (muxes) {
            parts.push_back(&value);
            return;
        }
        logicParts(value.as<ConditionalExpression>().left(), parts, muxes, depth);
        logicParts(value.as<ConditionalExpression>().right(), parts, muxes, depth);
        return;
    case EK::ElementSelect:
    case EK::RangeSelect: {
        const auto& whole = selectedBase(value);
        if (muxes && !selectedIndices(value, whole))
            parts.push_back(&value);
        else
            logicParts(whole, parts, muxes, depth);
        return;
    }
    case EK::MemberAccess:
        logicParts(value.as<MemberAccessExpression>().value(), parts, muxes, depth);
        return;
    case EK::UnaryOp:
    case EK::BinaryOp:
    case EK::Inside:
        parts.push_back(&value);
        return;
    case EK::Call:
        break;
    default:
        return;
    }
    const auto& call = value.as<CallExpression>();
    if (call.isSystemCall()) {
        parts.push_back(&value);
        return;
    }
    const auto* sub = std::get<0>(call.subroutine);
    // A function's value is its return value; a task's, its one output.
    const ValueSymbol* target = sub->returnValVar;
    if (!target) {
        std::vector<const ValueSymbol*> outputs;
        for (const auto* formal : sub->getArguments())
            if (formal->direction == ArgumentDirection::Out)
                outputs.push_back(formal);
        if (outputs.size() == 1)
            target = outputs.front();
    }
    const auto* result = target && depth < 8 ? subroutineResult(*sub, *target) : nullptr;
    std::vector<const Expression*> inside;
    std::vector<SignalBits> reads;
    if (result) {
        logicParts(*result, inside, muxes, depth + 1);
        collectReads(*result, reads);
    }
    const auto formals = sub->getArguments();
    // A local holds what the body computed into it.
    if (!result || !inside.empty() || std::ranges::any_of(reads, [&](const SignalBits& read) {
            const auto* scope = read.symbol ? read.symbol->getParentScope() : nullptr;
            while (scope && &scope->asSymbol() != sub)
                scope = scope->asSymbol().getParentScope();
            return scope && std::ranges::find(formals, read.symbol) == formals.end();
        })) {
        parts.push_back(&value);
        return;
    }
    for (size_t i = 0; i < formals.size() && i < call.arguments().size(); ++i)
        if (std::ranges::find(reads, formals[i], &SignalBits::symbol) != reads.end())
            logicParts(*call.arguments()[i], parts, muxes, depth + 1);
}

bool computedValue(const slang::ast::Expression& expr) {
    std::vector<const slang::ast::Expression*> parts;
    logicParts(expr, parts, true);
    return !parts.empty();
}

struct BlockValue {
    std::vector<SignalBits> reads;
    std::vector<std::string> data;
    std::vector<std::string> logic; // the names in `data` that pass through logic
};
struct LocalValue {
    std::vector<std::pair<SignalBits, Projection>> routes;
    svlens::IndexMask known;
    const AssignInfo* blocking_source = nullptr;

    // More than one statement can have stored it.
    void setLogic() {
        known = {};
        blocking_source = nullptr;
        for (auto& [_, via] : routes)
            via.logic = true;
    }
};
using LocalValues = std::unordered_map<const slang::ast::ValueSymbol*, LocalValue>;

// A blocking store can use the address captured by a previous one.
// Only a direct local copy is a substitute for a named selector.
svlens::IndexMask snapshotBits(const slang::ast::Expression& expr, const LocalValues& locals) {
    if (const auto* name = expr.as_if<slang::ast::NamedValueExpression>()) {
        if (const auto it = locals.find(&name->symbol); it != locals.end())
            return it->second.known;
        return {};
    }
    return svlens::fixedIndexBits(expr);
}

std::optional<SignalBits> storedTarget(const slang::ast::Expression& expr, const LocalValues& locals) {
    using namespace slang::ast;
    if (const auto* bit = expr.as_if<ElementSelectExpression>(); bit && bit->value().type->isSimpleBitVector() &&
                                                                 bit->value().type->hasFixedRange() &&
                                                                 bit->selector().kind == ExpressionKind::NamedValue) {
        const auto range = bit->value().type->getFixedRange();
        const auto known = snapshotBits(bit->selector(), locals);
        if (known.fixed) {
            const auto mask = svlens::indexMask(bit->selector(), range, known);
            auto word = signalBits(bit->value());
            if (mask.fixed && word && !word->uncertainSelection()) {
                word->selectRows(range, 1, mask);
                if (mask.fixed == UINT64_MAX && word->exact)
                    word->stride = 0;
                return word;
            }
        }
    }
    return signalBits(expr);
}

// Adds routes to a value in the order found, each once.
class RouteAdder {
public:
    explicit RouteAdder(LocalValue& value) : routes_(value.routes) {
        for (size_t i = 0; i < routes_.size(); ++i)
            known_.insert(i);
    }
    void add(SignalBits read, const Projection& via) {
        if (via.inactive)
            return;
        routes_.emplace_back(std::move(read), via);
        if (!known_.insert(routes_.size() - 1).second)
            routes_.pop_back();
    }
    void add(const LocalValue& other) {
        for (const auto& [read, via] : other.routes)
            add(read, via);
    }

private:
    using Routes = decltype(LocalValue::routes);
    struct ByRoute { // hashes and compares the routes at two places of the list
        const Routes& routes;
        size_t operator()(size_t i) const {
            const auto& [read, via] = routes[i];
            size_t hash = std::hash<const void*>{}(read.signal());
            for (const auto bit : {read.bits.lo, read.bits.hi, via.output.lo, via.output.hi})
                hash = hash * 1000003 + size_t(bit);
            return hash;
        }
        bool operator()(size_t a, size_t b) const { return routes[a] == routes[b]; }
    };

    Routes& routes_;
    std::unordered_set<size_t, ByRoute, ByRoute> known_{0, ByRoute{routes_}, ByRoute{routes_}};
};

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
        part.broadcast = (part.broadcast && route.positional) || (route.broadcast && part.positional);
        part.positional &= route.positional;
        part.control |= route.control;
        part.logic |= route.logic;
        part.mux |= route.mux;
        part.guard |= route.guard;
        if (part.operation.empty())
            part.operation = route.operation;
        push(std::move(read), part);
    }
}

LocalValue captureLocal(const slang::ast::Expression& expr, BitRange want, const LocalValues& locals,
                        const Projection& to) {
    LocalValue result;
    RouteAdder adder(result);
    auto save = [&](SignalBits read, Projection via) { adder.add(std::move(read), via); };
    routeReads(expr, want, to, [&](SignalBits read, Projection via) {
        via.guard = to.control || (via.control && via.operation != "?:");
        if (const auto it = locals.find(read.signal()); it != locals.end())
            expandLocal(it->second, read.bits, via, save);
        else
            save(std::move(read), via);
    });
    return result;
}

// Where `target` starts in the left side of an assignment, or in the part `lhs` of it.
std::optional<int64_t> placeIn(const slang::ast::Expression& lhs, const slang::ast::Expression& target) {
    if (&lhs == &target)
        return 0;
    const auto [parts, ordered] = targetList(lhs);
    int64_t place = 0;
    for (auto part = parts.rbegin(); ordered && part != parts.rend() && *part; ++part) {
        const auto width = widthOf(**part);
        if (width == kAllBits)
            break;
        if (const auto inside = placeIn(**part, target))
            return place + *inside;
        place += width;
    }
    return std::nullopt;
}

// The bits of its value that a write copies to `bits` in order, as a stream does not. `{n, m} <= f;` writes
// one bit of `f` to each of its targets.
std::optional<BitRange> storedBits(const AssignInfo& write, BitRange bits) {
    const auto& lhs = write.assignment->left();
    const auto width = bits.hi - bits.lo;
    if (widthOf(*write.value) == width && lhs.kind != slang::ast::ExpressionKind::Streaming)
        return BitRange{0, width};
    const auto place = widthOf(*write.value) == widthOf(lhs) ? placeIn(lhs, *write.target) : std::nullopt;
    return place ? std::optional(BitRange{*place, *place + width}) : std::nullopt;
}

// Whether a loop over `i` copies elements in place, as `t[i] = s[i]` does. Leaves `t` and `s` of the two sides then.
bool loopCopies(const std::vector<const slang::ast::ValueSymbol*>& counters, const slang::ast::Expression*& target,
                const slang::ast::Expression*& value) {
    using namespace slang::ast;
    for (bool copies = false;; copies = true) {
        const auto* to = target->as_if<ElementSelectExpression>();
        const auto* from = value->as_if<ElementSelectExpression>();
        const auto* index = to ? to->selector().as_if<NamedValueExpression>() : nullptr;
        const auto* same = from ? from->selector().as_if<NamedValueExpression>() : nullptr;
        if (!index || !same || &index->symbol != &same->symbol ||
            std::ranges::find(counters, &index->symbol) == counters.end() || !to->value().type->hasFixedRange() ||
            !from->value().type->hasFixedRange() ||
            to->value().type->getFixedRange() != from->value().type->getFixedRange())
            return copies;
        target = &to->value();
        value = &from->value();
    }
}

// What a write reads in its value, its indices and the first `guards` of its conditions.
std::vector<SignalBits> readsOf(const AssignInfo& assign, size_t guards) {
    std::vector<SignalBits> reads;
    // A task call standing for an output reads only what reaches that output.
    const CallOutputScope output(assign.assignment && assign.assignment->isLValueArg() ? assign.assignment : nullptr);
    if (assign.value)
        collectReads(*assign.value, reads);
    if (assign.target)
        collectIndexReads(*assign.target, reads);
    for (size_t i = 0; i < guards; ++i)
        collectReads(*assign.guards[i], reads);
    return reads;
}

// Whether a read has the name of its signal or of a member of it. That of a modport expression has the name of the port.
static bool hasOwnName(const SignalBits& read) {
    const auto* signal = read.signal();
    return signal && read.name.starts_with(signal->name) &&
           (read.name.size() == signal->name.size() || read.name[signal->name.size()] == '.');
}

// Names two signals of one name by their paths, as those of a module and of an interface whose function it calls.
// `data` has the signals that reach the value, and whether through logic.
static void separateNames(BlockValue& value, const std::vector<std::pair<const slang::ast::ValueSymbol*, bool>>& data) {
    std::unordered_map<std::string, const slang::ast::ValueSymbol*> first;
    std::set<std::string> shared;
    for (const auto& read : value.reads)
        if (hasOwnName(read) && first.emplace(read.name, read.signal()).first->second != read.signal())
            shared.insert(read.name);
    for (const auto& read : value.reads)
        if (!hasOwnName(read))
            shared.erase(read.name);
    for (const auto& name : shared) {
        const bool passes = std::erase(value.data, name), computed = std::erase(value.logic, name);
        for (auto& read : value.reads) {
            if (read.name != name || !hasOwnName(read))
                continue;
            const auto* signal = read.signal();
            read.name = signal->getHierarchicalPath() + name.substr(signal->name.size());
            for (const auto& [source, logic] : data)
                if (source == signal && passes) {
                    if (std::ranges::find(value.data, read.name) == value.data.end())
                        value.data.push_back(read.name);
                    if (logic && computed)
                        value.logic.push_back(read.name);
                }
        }
    }
}

BlockValue connectionReads(const AssignInfo& assign, const LocalValues& locals) {
    BlockValue value;
    std::vector<std::pair<const slang::ast::ValueSymbol*, bool>> data;
    value.reads = readsOf(assign, assign.guards.size());
    {
        const CallOutputScope output(assign.assignment && assign.assignment->isLValueArg() ? assign.assignment
                                                                                           : nullptr);
        std::vector<const slang::ast::Expression*> parts;
        if (assign.value)
            logicParts(*assign.value, parts);
        for (const auto* part : parts)
            collectReferencedSignals(*part, value.logic);
        auto note = [&](const slang::ast::Expression& expr, bool logic) {
            std::vector<SignalBits> reads;
            collectReads(expr, reads);
            for (const auto& read : reads)
                data.emplace_back(read.signal(), logic);
        };
        if (assign.value && value.reads.size() > 1)
            note(*assign.value, false);
        for (const auto* part : parts)
            if (value.reads.size() > 1)
                note(*part, true);
    }
    value.data = assign.rhs_signals;
    if (!locals.empty()) {
        std::vector<SignalBits> expanded;
        for (const auto& read : value.reads) {
            const auto it = locals.find(read.signal());
            if (it == locals.end()) {
                expanded.push_back(read);
                continue;
            }
            const auto& input = it->second;
            const bool isData =
                std::find(assign.rhs_signals.begin(), assign.rhs_signals.end(), read.name) != assign.rhs_signals.end();
            const bool logic = std::ranges::find(value.logic, read.name) != value.logic.end();
            if (isData)
                std::erase(value.data, read.name);
            expandLocal(input, read.bits, {read.bits, true}, [&](SignalBits source, Projection via) {
                if (isData && !via.guard && !source.name.empty()) {
                    const bool computed = logic || via.logic || via.mux;
                    for (auto* names : {&value.data, computed ? &value.logic : nullptr})
                        if (names && std::ranges::find(*names, source.name) == names->end())
                            names->push_back(source.name);
                    data.emplace_back(source.signal(), computed);
                }
                expanded.push_back(std::move(source));
            });
        }
        value.reads = std::move(expanded);
    }
    separateNames(value, data);
    return value;
}

// What the statements of an always block find in the variables that it writes with blocking
// assignments: the last value stored, not the one that the flop still holds.
class StoredValues {
public:
    explicit StoredValues(const std::vector<AssignInfo>& writes) {
        for (const auto& write : writes)
            if (const auto* symbol = writtenVariable(*write.target); symbol && !write.assignment->isNonBlocking())
                writes_[symbol].push_back(&write);
        if (writes_.empty())
            return;
        // A complete set of later arms hides the seed at D, including
        // when an arm reads that seed as data or control. readBy still
        // forwards it to those reads. Never mix scheduling regions to
        // decide that an NBA is guaranteed.
        for (bool queued : {true, false}) {
            std::unordered_map<const slang::ast::ValueSymbol*, WrittenArms> covered;
            for (const auto& write : writes | std::views::reverse) {
                if (write.assignment->isNonBlocking() != queued)
                    continue;
                const auto* symbol = namedSignal(*write.target);
                if (!symbol || !writes_.contains(symbol) || whole_.contains(symbol) ||
                    !symbol->getType().isSimpleBitVector() || write.in_loop || write.body_guards || write.skippable ||
                    write.assignment->timingControl || write.assignment->isCompound() ||
                    write.assignment->isLValueArg())
                    continue;
                if (write.path.empty() ? write.guards.empty() : covered[symbol].add(write, {}))
                    whole_[symbol] = &write;
            }
        }
    }

    bool overwritten(const AssignInfo& write, const FFNode& dest) const {
        if (write.assignment->isNonBlocking() || write.assignment->timingControl || write.in_loop ||
            write.assignment->isLValueArg() || dest.overlaps || !dest.parts.empty())
            return false;
        const auto it = whole_.find(dest.variable);
        if (it == whole_.end() || it->second->statement == write.statement)
            return false;
        return it->second->assignment->isNonBlocking() || it->second > &write;
    }

    // Whether add() keeps nothing any more.
    bool full() const { return work_ > MaxWork; }

    // The variables that `write` does not find as the last clock edge left them. Call add() with
    // each write before the next one is asked for.
    LocalValues readBy(const AssignInfo& write) {
        LocalValues values;
        if (writes_.empty())
            return values;
        std::vector<Found> found = valuesOf(readsOf(write, write.body_guards), sv_cdccheck::readBy(write));
        std::vector<SignalBits> skipped;
        for (const auto* condition : write.jumps)
            collectReads(*condition, skipped);
        const auto jumps = valuesOf(skipped, {nullptr, write.path, write.jumps});
        found.insert(found.end(), jumps.begin(), jumps.end());
        // A condition is read before anything in its branch runs: once, for the first write there.
        for (size_t i = 0; i < write.path.size(); ++i) {
            const auto [it, added] = conditions_.try_emplace(write.path[i].statement);
            if (added) {
                const auto read = conditionsOf(write, i);
                std::vector<SignalBits> reads;
                for (const auto* condition : read.expressions)
                    collectReads(*condition, reads);
                it->second = valuesOf(reads, read);
            }
            found.insert(found.end(), it->second.begin(), it->second.end());
        }
        for (const auto& [symbol, value, stored] : found) {
            if (!stored)
                continue;
            const auto [it, added] = values.try_emplace(symbol, value);
            if (added)
                continue;
            RouteAdder(it->second).add(value);
            it->second.setLogic();
        }
        for (const auto& [symbol, value, stored] : found)
            if (const auto it = values.find(symbol); !stored && it != values.end()) {
                RouteAdder(it->second).add(value);
                it->second.setLogic();
            }
        return values;
    }

    void add(const AssignInfo& write, const LocalValues& values) {
        const auto* symbol = writtenVariable(*write.target);
        if (write.assignment->isNonBlocking() || !symbol || full())
            return;
        const CallOutputScope scope(write.assignment->isLValueArg() ? write.assignment : nullptr);
        const auto counters = loopCounters(write);
        const auto *to = write.target, *value = write.value;
        const bool copies = loopCopies(counters, to, value);
        auto target = storedTarget(*to, values);
        // A runtime index can only update the rows that its fixed bits
        // allow. Use one interval for consecutive single-bit targets.
        const bool byRow = target && target->exact && target->stride && !write.in_loop;
        if (byRow && target->stride == 1)
            target->mergeWholeRows();
        const auto bits =
            target && (!target->stride || byRow) ? target->bits : BitRange{0, widthOf(&symbol->getType())};
        std::optional<BitRange> taken;
        if (target && target->exact && (!target->stride || (byRow && bits.hi - bits.lo == widthOf(*to))))
            taken = copies ? BitRange{} : storedBits(write, bits);
        Store store{&write,
                    captureLocal(*value, taken.value_or(BitRange{}), values, {bits, taken.has_value()}),
                    {},
                    bits,
                    target && !target->uncertainSelection() && !write.in_loop && !write.assignment->timingControl};
        if (store.fixed && bits.lo >= 0 && bits.hi <= 32 && taken && widthOf(*value) == bits.hi - bits.lo) {
            const auto known = snapshotBits(*value, values);
            store.value.known = {known.fixed << bits.lo, known.value << bits.lo};
        }
        // The loops around the write settle what their counters pick.
        std::erase_if(store.value.routes, [&](const auto& route) {
            return route.second.control && std::ranges::find(counters, route.first.signal()) != counters.end();
        });
        // Any other mux. valueOf() knows it of an earlier `if`.
        std::vector<BitRange> muxes;
        for (const auto& [_, via] : store.value.routes)
            if (via.control && via.operation != "if" && std::ranges::find(muxes, via.output) == muxes.end())
                muxes.push_back(via.output);
        for (auto& [_, via] : store.value.routes)
            via.mux |= std::ranges::any_of(
                muxes, [&](const BitRange& output) { return !intersect(output, via.output).empty(); });
        RouteAdder condition(store.condition);
        for (const auto* guard : write.guards)
            condition.add(captureLocal(*guard, {}, values, {bits, false, true, "if"}));
        std::vector<SignalBits> indices;
        collectIndexReads(*write.target, indices);
        const Projection address{.output = bits, .control = true, .operation = "index", .guard = true};
        for (auto& index : indices) {
            // The address, like the RHS, observes earlier blocking writes.
            if (const auto it = values.find(index.signal()); it != values.end())
                expandLocal(it->second, index.bits, address,
                            [&](SignalBits pin, Projection via) { condition.add(std::move(pin), via); });
            else
                condition.add(std::move(index), address);
        }
        const auto rows = byRow ? target->count : 1;
        work_ += rows * (store.value.routes.size() + store.condition.routes.size());
        if (full())
            return;
        if (rows > 1) {
            // Offset the receiver pins, keeping the source columns.
            for (auto* part : {&store.value, &store.condition}) {
                auto& routes = part->routes;
                const auto count = routes.size();
                routes.reserve(rows * count);
                for (int64_t i = 1; i < rows; ++i)
                    for (size_t j = 0; j < count; ++j) {
                        auto& via = routes.emplace_back(routes[j]).second;
                        via.output = shifted(via.output, target->rowOffset(i));
                    }
            }
            store.bits.hi += target->rowOffset(rows - 1);
        }
        stores_[symbol].push_back(std::move(store));
    }

private:
    // shortcut: past this many routes read and stored, about 0.5 s and 1.2 GB, the order of the statements
    // no longer counts; raise it if a long block uses one variable for unrelated values
    static constexpr size_t MaxWork = 1 << 22;

    struct Store {
        const AssignInfo* write;
        LocalValue value, condition;
        BitRange bits;
        bool fixed;
    };
    struct Found {
        const slang::ast::ValueSymbol* symbol;
        LocalValue value;
        bool stored; // by this run of the block, on some path
    };

    std::vector<Found> valuesOf(const std::vector<SignalBits>& reads, const BlockRead& at) {
        std::vector<Found> found;
        for (const auto& read : reads) {
            const auto* symbol = read.signal();
            if (!writes_.contains(symbol) || std::ranges::find(found, symbol, &Found::symbol) != found.end())
                continue;
            auto value = full() ? Found{} : valueOf(read, at);
            if (full())
                value = {symbol, anyValue(read), true};
            found.push_back(std::move(value));
        }
        return found;
    }

    Found valueOf(const SignalBits& read, const BlockRead& at) {
        LocalValue value;
        RouteAdder adder(value);
        const AssignInfo* last = nullptr; // hides all earlier writes and the flop
        std::vector<const Store*> sources;
        bool parts = true; // writes to different parts copy what they store, as one write of the whole does
        bool stored = false;
        uint64_t touched = 0;
        // The branches of each if and case that a later store fills on every way to the read.
        WrittenArms assigned;
        auto fills = [&](const AssignInfo& write) {
            return at.statement && reaches(write, {nullptr, write.path, at.expressions}) == Reach::All &&
                   assigned.add(write, at.path);
        };
        const auto& stores = stores_[read.signal()];
        // A read can assemble several fields. Even when no one write
        // replaces the whole value, a later slice can hide older pins.
        // Disjoint intervals by upper bound. A bus assembled one bit
        // at a time should only pay for overlapping slices.
        std::map<int64_t, int64_t> replaced;
        auto replace = [&](BitRange bits) {
            auto it = replaced.lower_bound(bits.lo);
            while (it != replaced.end() && it->second <= bits.hi) {
                bits.lo = std::min(bits.lo, it->second);
                bits.hi = std::max(bits.hi, it->first);
                it = replaced.erase(it);
            }
            replaced.emplace_hint(it, bits.hi, bits.lo);
        };
        auto keep = [&](const SignalBits& source, const Projection& via) {
            auto it = replaced.upper_bound(via.output.lo);
            if (it == replaced.end() || it->second >= via.output.hi) {
                adder.add(source, via);
                return;
            }
            std::vector<BitRange> hidden;
            for (; it != replaced.end() && it->second < via.output.hi; ++it) {
                ++work_;
                if (full())
                    return;
                hidden.push_back({it->second, it->first});
            }
            for (auto span : without(via.output, std::move(hidden))) {
                auto pin = source;
                if (via.positional)
                    pin.bits = shifted(span, source.bits.lo - via.output.lo);
                auto part = via;
                part.output = span;
                adder.add(std::move(pin), part);
            }
        };
        auto take = [&](const LocalValue& part) {
            work_ += 1 + part.routes.size();
            for (const auto& [source, via] : part.routes)
                keep(source, via);
        };
        for (auto store = stores.rbegin(); store != stores.rend() && !last && !full(); ++store) {
            // The conditions of a jump are read somewhere before the statement.
            const auto reach = at.statement ? reaches(*store->write, at) : Reach::Some;
            if (reach == Reach::None)
                continue;
            const auto& write = *store->write;
            const bool direct = store->fixed && write.path.empty() && write.guards.empty() && !write.skippable &&
                                !write.assignment->isCompound();
            const bool fillsSlice = at.statement && (direct || fillsPart(write, at));
            // Any later store can invalidate an earlier constant bit.
            if (touched != UINT32_MAX) {
                if (fillsSlice && store->fixed) {
                    const auto known = store->value.known;
                    value.known.fixed |= known.fixed & ~touched;
                    value.known.value |= known.value & ~touched;
                }
                auto lowBits = [](int64_t n) { return (uint64_t{1} << std::clamp<int64_t>(n, 0, 32)) - 1; };
                touched |= lowBits(store->bits.hi) & ~lowBits(store->bits.lo);
            }
            const bool part = fillsSlice && std::ranges::none_of(sources, [&](const Store* later) {
                                  return !intersect(store->bits, later->bits).empty();
                              });
            stored = true;
            // A constant only sets or clears the bits, as it does in a flop.
            if (!store->value.routes.empty()) {
                parts &= part;
                sources.push_back(&*store);
            }
            take(store->value);
            if ((reach != Reach::All && !part) || write.reads_counter)
                take(store->condition);
            if (reach == Reach::All || fills(*store->write))
                last = store->write;
            else if (fillsSlice && store->fixed)
                replace(store->bits);
        }
        const auto held = read.whole();
        // An earlier pass of a loop can have stored it, and what it stored can be from the pass before.
        std::vector<const AssignInfo*> passed;
        Writes rest = {}; // of the variables followed, those that are not in `passed`
        auto follow = [&](const slang::ast::ValueSymbol* symbol, const BlockRead& from, const AssignInfo* reader) {
            const auto it = writes_.find(symbol);
            if (it == writes_.end())
                return;
            auto& writes = rest.try_emplace(symbol, it->second).first->second;
            work_ += writes.size();
            for (auto& write : writes)
                if (write->in_loop && (reachesNextPass(*write, from) ||
                                       (reader && write < reader && reaches(*write, from) != Reach::None)))
                    passed.push_back(std::exchange(write, nullptr));
            std::erase(writes, nullptr);
        };
        if (!last || !std::ranges::all_of(at.path, [&](const BlockStep& step) {
                return step.arm || std::ranges::find(last->path, step) != last->path.end();
            }))
            follow(read.signal(), at, nullptr);
        for (size_t i = 0; i < passed.size() && !full(); ++i) {
            auto from = sv_cdccheck::readBy(*passed[i]);
            from.expressions.insert(from.expressions.end(), passed[i]->guards.begin(), passed[i]->guards.end());
            for (auto& source : readsOf(*passed[i], passed[i]->guards.size())) {
                follow(source.signal(), from, passed[i]);
                if (const auto it = stores_.find(source.signal()); it != stores_.end())
                    for (const auto& store : it->second) // before the loop: `passed` has the others
                        if (!store.write->in_loop && reaches(*store.write, from) != Reach::None)
                            for (const auto* part : {&store.value, &store.condition}) {
                                work_ += 1 + part->routes.size();
                                expandLocal(*part, source.bits, {held.bits},
                                            [&](SignalBits read, Projection via) { adder.add(std::move(read), via); });
                            }
                adder.add(std::move(source), {held.bits});
            }
        }
        if (!passed.empty())
            value.known = {};
        if (!last)
            keep(held, {held.bits, true});
        if (sources.empty() || !(parts || (sources.size() == 1 && last)) || !passed.empty())
            for (auto& [_, via] : value.routes)
                via.mux = true;
        // Only name the producer when every path overwrites the previous Q.
        // Constant opposite arms are allowed but two data sites are ambiguous.
        if (last && sources.size() == 1 && passed.empty() && !full()) {
            const auto& write = *sources.front()->write;
            if (!write.in_loop && !write.skippable && !write.assignment->isCompound() &&
                !write.assignment->timingControl && namedSignal(*write.target) == read.signal())
                value.blocking_source = &write;
        }
        return {read.signal(), std::move(value), stored || !passed.empty()};
    }

    // Everything that any order of the statements can leave in the variable.
    const LocalValue& anyValue(const SignalBits& read) {
        const auto [it, added] = any_.try_emplace(read.signal());
        auto& value = it->second;
        if (!added)
            return value;
        RouteAdder adder(value);
        const auto held = read.whole();
        adder.add(held, {held.bits});
        std::vector<const slang::ast::ValueSymbol*> followed{read.signal()};
        for (size_t i = 0; i < followed.size(); ++i)
            if (const auto writes = writes_.find(followed[i]); writes != writes_.end())
                for (const auto* write : writes->second)
                    for (auto& source : readsOf(*write, write->guards.size())) {
                        if (std::ranges::find(followed, source.signal()) == followed.end())
                            followed.push_back(source.signal());
                        adder.add({source.symbol, source.external, {}, false, std::move(source.name)}, {held.bits});
                    }
        value.setLogic();
        return value;
    }

    using Writes = std::unordered_map<const slang::ast::ValueSymbol*, std::vector<const AssignInfo*>>;
    Writes writes_;
    std::unordered_map<const slang::ast::ValueSymbol*, const AssignInfo*> whole_;
    std::unordered_map<const slang::ast::ValueSymbol*, std::vector<Store>> stores_;
    std::unordered_map<const slang::ast::Statement*, std::vector<Found>> conditions_;
    std::unordered_map<const slang::ast::ValueSymbol*, LocalValue> any_;
    size_t work_ = 0;
};

struct Feed {
    ScalarPath scalar = ScalarPath::Unknown;
    TraceGap incomplete;
    std::vector<Origin> origins;
    std::vector<BitRange> undriven; // the bits that take data from a signal without a known driver
    std::vector<FFNode*> flops;
    bool logic = false;
    bool ambiguous_driver = false;
    bool truncated = false;
    // Sampling bit routes can preserve every participating FF. A cut
    // through the samples or a dropped source invalidates that guarantee.
    bool missing_sources = false;
    bool extra_row_groups = false;
    bool mayOmitSources() const {
        return truncated || missing_sources || (incomplete.issues & (TraceGap::feedback | TraceGap::traversal));
    }
    size_t compacted = 0;

    // Exact source slices that share an output and flags. Positions refer
    // to the original sorted order. Never infer missing pins between them.
    struct Selector {
        uint16_t position, head;
        uint16_t lo, hi;
        LogicPaths::Id path;
    };
    static_assert(TraceGap::maxOrigins * sizeof(Origin) / sizeof(Selector) + TraceGap::maxOrigins < UINT16_MAX);
    struct SelectorRows {
        std::vector<Selector> lanes;
        // Most paths never rejoin. Preserve every fork when they do.
        std::vector<LogicPaths::Id> forks;
    };
    std::shared_ptr<const SelectorRows> parts;
    size_t slots() const {
        if (!parts)
            return origins.size();
        const auto bytes = parts->lanes.size() * sizeof(Selector) + parts->forks.size() * sizeof(LogicPaths::Id);
        return origins.size() + (bytes + sizeof(Origin) - 1) / sizeof(Origin);
    }
    std::vector<Origin> expanded() const {
        assert(parts && !projected);
        const auto& heads = routes();
        std::vector<Origin> out;
        out.reserve(heads.size() + parts->lanes.size());
        size_t next = 0;
        for (size_t i = 0; i < parts->lanes.size(); ++i) {
            const auto& p = parts->lanes[i];
            while (out.size() < p.position)
                out.push_back(heads[next++]);
            auto o = heads[p.head];
            o.source = {p.lo, p.hi};
            o.path = p.path;
            o.fork = parts->forks.empty() ? 0 : parts->forks[i];
            out.push_back(o);
        }
        out.insert(out.end(), heads.begin() + next, heads.end());
        return out;
    }
    void unpack() {
        if (parts) {
            const bool ordered = compacted == origins.size();
            origins = expanded();
            shared = nullptr;
            parts.reset();
            compacted = ordered ? origins.size() : 0;
        }
    }

    // Only completed entries in the bit-tracing memo can lend their
    // storage. They are immutable and live until the walk finishes.
    const std::vector<Origin>* shared = nullptr;
    LogicPaths::Id suffix = 0;
    // Folded copies share bit ranges. Retain their individual path IDs
    // so the order of joins and the alternate RTL examples stay stable.
    std::shared_ptr<const std::vector<LogicPaths::Id>> projected;
    const std::vector<Origin>& routes() const { return shared ? *shared : origins; }
    LogicPaths::Id pathAt(size_t i) const { return projected ? (*projected)[i] : routes()[i].path; }
};

auto originKey(const Origin& o) {
    return std::tie(o.ff, o.port, o.inactive, o.control, o.source.lo, o.source.hi, o.output.lo, o.output.hi,
                    o.positional, o.broadcast, o.word_read);
}

bool originBefore(const Origin& a, const Origin& b) {
    // Allocation order varies between elaborations. Once a projection
    // reaches its limit the order decides which lanes remain visible.
    if (a.ff != b.ff) {
        if (!a.ff || !b.ff)
            return !a.ff;
        if (const auto order = a.ff->hier_path.compare(b.ff->hier_path))
            return order < 0;
        // Several procedural writers can share the same hierarchical name.
        for (auto* other = a.ff->same_path; other; other = other->same_path)
            if (other == b.ff)
                return true;
        return false;
    }
    if (a.port != b.port) {
        // Both are inputs of the root scope. Ac_cdc02 uses the first
        // declared input as the primary site of a combined-port hazard.
        if (!a.port || !b.port)
            return !a.port;
        if (a.port->getIndex() != b.port->getIndex())
            return a.port->getIndex() < b.port->getIndex();
        return a.port->name < b.port->name;
    }
    return originKey(a) < originKey(b);
}

void mergeOrigin(Origin& prior, const Origin& origin, LogicPaths* evidence) {
    prior.repeated = true;
    prior.loss = std::max(prior.loss, origin.loss);
    // Never grant a pooled budget to a coalesced path that did not qualify.
    prior.refine &= origin.refine;
    prior.logic |= origin.logic;
    if (prior.path == LogicPaths::missing) {
        prior.path = origin.path;
        prior.fork = origin.fork;
    } else if (evidence && !prior.fork && !origin.inactive && origin.ff) {
        prior.fork = prior.path == origin.path ? origin.fork : evidence->fork(prior.path, origin.path);
    }
    // Equal routes can reach both a guard and an index. Preserve
    // mux evidence and choose a stable witness across sort orders.
    auto rank = [](std::string_view op) { return std::tuple{op != "if" && op != "?:", op.empty(), op}; };
    if (origin.operation != prior.operation && rank(origin.operation) < rank(prior.operation))
        prior.operation = origin.operation;
}

// Mux selectors and reduced data lanes can share every field except the
// source range and RTL path. Never group a selector with a data operand.
void packSelectors(Feed& feed) {
    auto& paths = feed.origins;
    auto key = [](const Origin& o) {
        return std::tuple(o.control, o.output.lo, o.output.hi, bool(o.guard), bool(o.logic), bool(o.repeated),
                          o.operation, o.word_read);
    };
    std::map<decltype(key(paths.front())), uint16_t> heads;
    Feed::SelectorRows rows;
    auto& parts = rows.lanes;
    size_t kept = 0;
    FFNode* ff = nullptr;
    for (size_t i = 0; i < paths.size(); ++i) {
        const auto& o = paths[i];
        if (o.ff && !o.port && !o.inactive && !o.positional && !o.broadcast && o.loss == Origin::Loss::None &&
            o.source.lo >= 0 && !o.source.empty() && o.source.hi <= UINT16_MAX) {
            if (ff != o.ff) {
                heads.clear();
                ff = o.ff;
            }
            const auto [it, fresh] = heads.try_emplace(key(o), uint16_t(kept));
            if (!fresh) {
                if (o.fork || !rows.forks.empty()) {
                    rows.forks.resize(parts.size());
                    rows.forks.push_back(o.fork);
                }
                parts.push_back({uint16_t(i), it->second, uint16_t(o.source.lo), uint16_t(o.source.hi), o.path});
                continue;
            }
        }
        paths[kept++] = o;
    }
    if (parts.empty())
        return;
    paths.resize(kept);
    parts.shrink_to_fit();
    rows.forks.shrink_to_fit();
    feed.parts = std::make_shared<const Feed::SelectorRows>(std::move(rows));
    feed.compacted = kept;
    // Skip marginal savings that would require repeated sorting on append.
    if (feed.slots() > TraceGap::maxOrigins - TraceGap::maxOrigins / 64)
        feed.unpack();
}

// Compact at net boundaries and under pressure. A projected read may have
// thousands of identical dependencies even when its input lanes are distinct.
void coalesce(Feed& feed, LogicPaths* evidence, bool pack) {
    feed.undriven = merged(std::move(feed.undriven));
    auto& paths = feed.origins;
    if (paths.size() < 2 || paths.size() == feed.compacted)
        return;
    feed.unpack();
    std::stable_sort(paths.begin(), paths.end(), originBefore);
    size_t count = 0;
    for (const auto& origin : paths) {
        if (count && originKey(paths[count - 1]) == originKey(origin))
            mergeOrigin(paths[count - 1], origin, evidence);
        else
            paths[count++] = origin;
    }
    paths.resize(count);
    if (count >= TraceGap::maxOrigins) {
        // A guard on an indexed write can reach every adjacent word.
        // One interval describes that same fanout without sampling away
        // data lanes. Keep holes, distinct expressions and forks separate.
        auto guard = [](const Origin& o) {
            return std::tuple(o.ff, o.port, o.source.lo, o.source.hi, o.control, o.positional, o.broadcast, o.inactive,
                              bool(o.guard), bool(o.logic), bool(o.repeated), o.operation, o.fork);
        };
        count = 0;
        size_t first = 0;
        std::vector<BitRange> live;
        for (const auto& origin : paths) {
            // Masked reads only prune an otherwise empty FF edge. A
            // later slice can still select an exclusively blocked lane,
            // so require complete coverage by this same launch FF.
            if (!count || paths[count - 1].ff != origin.ff) {
                first = count;
                live.clear();
            }
            if (origin.inactive && origin.ff && first < count) {
                if (live.empty() && !paths[first].inactive) {
                    for (size_t i = first; i < count && !paths[i].inactive; ++i)
                        live.push_back(paths[i].output);
                    live = merged(std::move(live));
                }
                const auto end = std::ranges::upper_bound(live, origin.output.lo, {}, &BitRange::lo);
                if (end != live.begin() && std::prev(end)->hi >= origin.output.hi)
                    continue;
            }
            if (count && origin.control && !origin.positional && !origin.broadcast &&
                paths[count - 1].word_read == origin.word_read && paths[count - 1].output.hi == origin.output.lo &&
                guard(paths[count - 1]) == guard(origin) &&
                (evidence ? evidence->samePath(paths[count - 1].path, origin.path)
                          : paths[count - 1].path == origin.path)) {
                paths[count - 1].output.hi = origin.output.hi;
                paths[count - 1].loss = std::max(paths[count - 1].loss, origin.loss);
                paths[count - 1].refine &= origin.refine;
            } else {
                paths[count++] = origin;
            }
        }
        paths.resize(count);
    }
    feed.compacted = count;
    if (pack && count >= TraceGap::maxOrigins)
        packSelectors(feed);
}

// On a genuine overflow, keep witnesses from different launch points.
// Repeating one source thousands of times must not evict an unrelated FF.
bool keepExamples(Feed& feed) {
    auto& paths = feed.origins;
    auto sample = [&](size_t minSize) {
        size_t kept = 0;
        for (size_t i = 0; i < paths.size();) {
            auto group = [](const Origin& o) { return std::tie(o.ff, o.port, o.inactive, o.control); };
            size_t last = i;
            while (last + 1 < paths.size() && group(paths[i]) == group(paths[last + 1]))
                ++last;
            if (last - i + 1 < minSize) {
                while (i <= last)
                    paths[kept++] = paths[i++];
                continue;
            }
            // Each survivor carries the loss through cached aliases and
            // coalescing. A hard cut that loses a source taints the whole FF.
            auto loss = Origin::Loss::SameSource;
            for (size_t j = i; j <= last; ++j) {
                const auto& o = paths[j];
                // A later slice can narrow a multi-bit positional source.
                if (o.loss == Origin::Loss::Mixed || o.source != paths[i].source || o.word_read != paths[i].word_read ||
                    o.broadcast || (o.positional && o.source.hi - o.source.lo != 1)) {
                    loss = Origin::Loss::Mixed;
                    break;
                }
            }
            paths[i].loss = paths[last].loss = loss;
            paths[kept++] = paths[i];
            if (minSize > 2)
                paths[kept++] = paths[last];
            i = last + 1;
        }
        paths.resize(kept);
        feed.compacted = kept;
        return kept < TraceGap::maxOrigins;
    };
    // Sample operands that use at least a quarter of the slots first.
    // If none qualify, keep both ends of each group, falling back to
    // one witness per source and role.
    return sample(TraceGap::maxOrigins / 4) || sample(3) || sample(2);
}

LogicPaths::Id recordStep(LogicPaths& paths, std::string_view name, std::string_view op, slang::SourceLocation site,
                          const Projection& via, bool possible) {
    const auto* part = via.indexed_read;
    const auto id = paths.step(name, op, part ? part->sourceRange.start() : site, via.control, possible,
                               via.write_guard ? via.write_guard->getHierarchicalPath() : std::string{});
    if (part && id != LogicPaths::missing && !paths.indexed_reads.contains(id)) {
        const auto range = part->value().type->getFixedRange();
        const auto mask = svlens::indexMask(part->left(), range);
        const int64_t elements = part->type->getFixedRange().fullWidth();
        paths.indexed_reads.emplace(
            id, IndexedRead{range.left, range.right, elements, widthOf(*part) / elements, mask.value, ~mask.fixed,
                            part->getSelectionKind() == slang::ast::RangeSelectionKind::IndexedDown});
    }
    return id;
}

// An inversion preserves lane identity in the bit model. Keep its display
// label separate from the operations that qualify synchronization rules.
std::string_view displayOperation(const slang::ast::Expression& expr, const Projection& via) {
    if (via.write_guard) {
        if (const auto* op = expr.as_if<slang::ast::BinaryExpression>())
            return slang::ast::OpInfo::getText(op->op);
        return "?:";
    }
    if (!via.operation.empty() || !via.logic)
        return via.operation;
    const auto* unary = expr.unwrapImplicitConversions().as_if<slang::ast::UnaryExpression>();
    return unary && unary->op == slang::ast::UnaryOperator::BitwiseNot ? "~" : "logic";
}

void project(Feed& into, const Feed& from, BitRange input, const Projection& via, bool soleCachedInput,
             LogicPaths* paths, LogicPaths::Id hop, slang::SourceLocation site, bool compact) {
    assert(!into.shared);
    into.extra_row_groups |= from.extra_row_groups;
    // A constant mask cuts even a cyclic cone. Keep its origins below
    // so the regular graph can discard the blocked reads.
    if (!via.inactive) {
        into.incomplete.merge(from.incomplete);
        into.missing_sources |= from.mayOmitSources();
        into.logic |= from.logic;
        into.ambiguous_driver |= from.ambiguous_driver;
    }
    for (const auto& bits : from.undriven)
        if (const auto part = intersect(bits, input); !part.empty() && !via.control && !via.inactive)
            into.undriven.push_back(via.positional ? shifted(part, via.output.lo - input.lo) : via.output);
    const auto& routes = from.routes();
    if (into.truncated)
        return;
    const auto suffix = paths ? paths->join(from.suffix, hop) : 0;
    // A sole, unmodified input can reuse even a large mux cone.
    // Partial overlaps and shifts still need per-origin projection.
    if (soleCachedInput && into.origins.empty() && via.positional && !via.control && !via.inactive &&
        via.operation.empty() && input.lo == via.output.lo && std::ranges::all_of(routes, [&](const Origin& o) {
            return !o.output.empty() && input.lo <= o.output.lo && o.output.hi <= input.hi;
        })) {
        into.shared = &routes;
        into.suffix = suffix;
        into.projected = from.projected;
        into.parts = from.parts;
        return;
    }
    if (!from.parts && soleCachedInput && into.origins.empty() && !via.positional && !via.control && !via.inactive &&
        !via.broadcast && !via.guard && !via.logic && via.operation.empty() && input == via.output && !routes.empty() &&
        std::ranges::all_of(routes,
                            [&](const Origin& o) { return !o.positional && !o.broadcast && o.output == input; })) {
        into.shared = &routes;
        if (paths) {
            auto ids = std::make_shared<std::vector<LogicPaths::Id>>();
            ids->reserve(routes.size());
            for (size_t i = 0; i < routes.size(); ++i) {
                const auto id = from.pathAt(i);
                ids->push_back(routes[i].ff && !routes[i].inactive ? paths->join(id, suffix) : id);
            }
            into.projected = std::move(ids);
        }
        return;
    }
    const auto expanded = from.parts ? from.expanded() : std::vector<Origin>{};
    const auto& rows = from.parts ? expanded : routes;
    if (into.origins.empty())
        into.origins.reserve(std::min(rows.size(), TraceGap::maxOrigins));
    for (size_t i = 0; i < rows.size(); ++i) {
        auto origin = rows[i];
        const auto overlap = intersect(origin.output, input);
        if (overlap.empty()) {
            if (!via.inactive && !origin.inactive && from.incomplete)
                into.missing_sources = true;
            continue;
        }
        // An indexed read or reduction maps all surviving occurrences to
        // the same output range. One matching sample then covers the group.
        if (origin.loss == Origin::Loss::SameSource && !via.positional && !via.broadcast)
            origin.loss = Origin::Loss::None;
        if (origin.positional)
            origin.source = shifted(overlap, origin.source.lo - origin.output.lo);
        origin.output = via.positional ? shifted(overlap, via.output.lo - input.lo) : via.output;
        origin.broadcast = (origin.broadcast && via.positional) || (origin.positional && via.broadcast);
        origin.positional &= via.positional;
        origin.control |= via.control;
        origin.inactive |= via.inactive;
        origin.logic |= via.logic;
        // An inactive read can only suppress its FF on this output range.
        // Source lanes carry no further evidence once a mask blocks them.
        if (origin.inactive) {
            origin.source = {};
            origin.word_read = {};
            origin.positional = origin.broadcast = false;
        }
        if (origin.broadcast) {
            origin.broadcast = !origin.control && !origin.logic && origin.source.hi == origin.source.lo + 1;
            if (origin.broadcast && origin.output.hi == origin.output.lo + 1) {
                origin.positional = true;
                origin.broadcast = false;
            }
        }
        origin.guard |= via.guard;
        if (!via.operation.empty())
            origin.operation = via.operation;
        if (paths && origin.ff && !origin.inactive)
            origin.path = paths->join(from.projected ? from.pathAt(i) : origin.path, suffix);
        // Charge the budget after clipping and projection. Keep the compacted
        // prefix searchable so a nearly full net tolerates repeated reads.
        if (into.slots() >= TraceGap::maxOrigins && into.compacted != into.origins.size())
            coalesce(into, paths, compact);
        if (into.compacted && !into.parts) {
            auto end = into.origins.begin() + into.compacted;
            auto it = std::lower_bound(into.origins.begin(), end, origin, originBefore);
            if (it != end && originKey(*it) == originKey(origin)) {
                mergeOrigin(*it, origin, paths);
                continue;
            }
        }
        if (into.slots() >= TraceGap::maxOrigins) {
            into.incomplete.merge({TraceGap::origins, site});
            if (compact)
                return;
            if (!keepExamples(into)) {
                into.truncated = true;
                return;
            }
        }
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
    bool inout = false; // only the flops that drive it are recorded
    std::vector<PortUse> uses;
};

// A resolution, kept for the rest of the run once final.
struct WalkEntry {
    Feed feed;
    size_t index = 0;                 // counts the visits
    const WalkEntry* first = nullptr; // of the loop that the signal is on: its feed is that of all of them
    bool done = false;
};
using WalkMemo = std::unordered_map<std::string, WalkEntry>;

// A blocking update reads a previous value in the block. Re-entering
// the same net in that case need not be a wire feeding itself.
struct OrderedValues {
    std::optional<BitModel> model;
    std::unordered_map<const slang::ast::ValueSymbol*, bool> known;
    bool exhausted = false;

    bool resolved(const slang::ast::ValueSymbol& symbol) {
        if (exhausted)
            return false;
        const auto [it, fresh] = known.try_emplace(&symbol, false);
        if (!fresh)
            return it->second;
        try {
            if (!model)
                model.emplace(symbol.getParentScope()->getCompilation());
            it->second = model->resolved(symbol, TraceGap::maxExpansions);
            return it->second;
        } catch (const BitGraph::TooLarge&) {
            exhausted = true;
            model.reset();
            return false;
        }
    }
};

struct ExtendedWalk {
    std::vector<PortSummary>* summary;
    const ClockDatabase* clocks;
    // Crossing-source fanout at an output port (Port_output) is
    // reported in default mode too; other port findings and the
    // structural port summary stay behind --extended-checks
    // (see reportPorts).
    bool report_output_boundaries = false;
    LogicPaths* paths = nullptr;
    std::map<std::string, TraceGap> incomplete;
    std::unordered_set<size_t> masked, unmapped;
    std::unordered_set<const FFNode*> missing_sources;
    WalkMemo memo, selector_retry;
    OrderedValues ordered;
    DriverInventory drivers;
    std::unordered_map<const slang::ast::ValueSymbol*, Boundary> ports;
    std::unordered_map<const slang::ast::ValueSymbol*, int> storage_depths;
    std::unordered_map<const FFNode*, std::vector<MemoryAccess>> writes;
    std::map<std::tuple<const FFNode*, int64_t, WordRead, uint32_t, uint32_t>, bool> read_fits;
    using RefinedRows = std::vector<std::pair<int, WordRead>>;
    std::map<std::tuple<const FFNode*, int64_t, WordRead>, RefinedRows> refined_rows;
};

thread_local ExtendedWalk* g_extended = nullptr;

int uniformReadDepth(const slang::ast::ValueSymbol* symbol) {
    if (!g_extended || !symbol)
        return 0;
    const auto& depths = g_extended->storage_depths;
    const auto found = depths.find(&canonicalSignal(*symbol));
    return found == depths.end() ? 0 : found->second;
}

thread_local const InstanceFrame* g_instance_frame = nullptr;
thread_local InstanceFactsCache* g_instance_facts = nullptr;
thread_local WalkMemo* g_walk_memo = nullptr;

// Use the driver only to bound the selected rows. The original index
// expression still supplies the control dependencies and RTL witness.
const slang::ast::Expression& addressDriver(const slang::ast::Expression& address) {
    using namespace slang::ast;
    if (!g_instance_facts || !address.type->isIntegral() || address.type->isSigned() ||
        address.type->getBitWidth() > 32)
        return address;
    const auto width = widthOf(address);
    const Expression* index = &address;
    for (int depth = 0; depth < 16; ++depth) {
        const auto* ref = index->as_if<NamedValueExpression>();
        if (!ref)
            break;
        const auto& symbol = ref->symbol;
        const auto found = g_instance_facts->find(ownerOf(symbol));
        if (found == g_instance_facts->end())
            break;
        const auto& facts = found->second;
        const auto drivers = facts.drivers.find(&symbol);
        if (drivers == facts.drivers.end() || drivers->second.size() != 1 || facts.inputs.contains(&symbol) ||
            facts.inouts.contains(&symbol) || facts.opaque.contains(&symbol) || facts.aliased_bits.contains(&symbol))
            break;
        if (const auto* net = symbol.as_if<NetSymbol>(); net && net->getDelay())
            break;
        const auto& driver = drivers->second.front();
        if (!driver.continuous || driver.writer || !driver.exact || driver.target_expr || driver.offset ||
            driver.target != BitRange{0, width} || !driver.value || !driver.value->type->isIntegral() ||
            driver.value->type->isSigned() || widthOf(*driver.value) != width)
            break;
        index = driver.value;
    }
    return *index;
}

// A signal of a path can be a wire rather than the FF that drives it, and
// another instance can drive it by a path. Enter that elaborated instance,
// including parent frames so that an input port there still resolves to
// the correct actual argument.
const InstanceFrame* frameOf(const slang::ast::InstanceSymbol* inst, std::deque<InstanceFrame>& frames) {
    std::vector<const slang::ast::InstanceSymbol*> path;
    while (inst) {
        path.push_back(inst);
        const auto* scope = inst->getParentScope();
        const auto* body = scope ? scope->getContainingInstance() : nullptr;
        inst = body ? body->parentInstance : nullptr;
    }
    const InstanceFrame* parent = nullptr;
    for (const auto* inst : std::views::reverse(path))
        parent = &frames.emplace_back(*inst, inst->getHierarchicalPath(), parent);
    return parent;
}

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
    std::map<std::string, std::unordered_set<const Symbol*>> high{};
    std::map<std::pair<std::string, const Stmt*>, const Stmt*> arms{};
    std::map<std::pair<std::string, const Driver*>, std::vector<BitRange>> blockedRows{};
    int budget = 2048;
    std::deque<InstanceFrame> frames{};

    bool needed(const AssignInfo& assign, const std::vector<SignalBits>& reads) const {
        if (!arms.empty() || !blockedRows.empty() || high.size() > 1)
            return true;
        if (high.empty())
            return false;
        for (auto* guard : assign.guards)
            if (simplify(root, *guard))
                return true;
        for (const auto& read : reads) {
            const auto it = cache.find(read.symbol ? &root.inst : ownerOf(*read.external));
            if (it == cache.end())
                continue;
            const auto drivers = it->second.drivers.find(read.signal());
            if (drivers != it->second.drivers.end())
                for (const auto& d : drivers->second)
                    if (d.value && simplify(root, *d.value))
                        return true;
        }
        return false;
    }

    // An enable can pass through a RAM wrapper and originate at a
    // sibling's output. Only an exact, single driver carries its value.
    void assertAlias(const InstanceFrame& frame, const Symbol* symbol, int depth) {
        if (!symbol || widthOf(&symbol->getType()) != 1 || depth > 64)
            return;
        const auto it = cache.find(&frame.inst);
        if (it == cache.end())
            return;
        const auto& facts = it->second;
        if (facts.inouts.contains(symbol) || facts.opaque.contains(symbol) || facts.aliased_bits.contains(symbol))
            return;
        const auto drivers = facts.drivers.find(symbol);
        const auto input = facts.inputs.find(symbol);
        if (drivers != facts.drivers.end() && (drivers->second.size() != 1 || input != facts.inputs.end()))
            return;
        if (!high[frame.path].insert(symbol).second)
            return;
        if (drivers == facts.drivers.end()) {
            if (frame.parent && input != facts.inputs.end() && widthOf(*input->second) == 1)
                assertAlias(*frame.parent, namedSignal(input->second->unwrapImplicitConversions()), depth + 1);
            return;
        }
        const auto& d = drivers->second.front();
        if (!d.exact || d.writer || d.shared || d.both_ways || d.target_expr || d.offset ||
            d.target != BitRange{0, 1} || d.base || d.logic || d.block)
            return;
        if (const auto* net = symbol->as_if<slang::ast::NetSymbol>(); net && net->getDelay())
            return;
        if (d.child) {
            const InstanceFrame child{*d.child, frame.path + d.child_path, &frame};
            assertAlias(child, d.port, depth + 1);
        } else if (d.continuous && d.value && widthOf(*d.value) == 1) {
            assertAlias(frame, namedSignal(d.value->unwrapImplicitConversions()), depth + 1);
        }
    }

    void require(const Expr& expr) {
        using namespace slang::ast;
        if (const auto* op = expr.as_if<BinaryExpression>();
            op &&
            (op->op == BinaryOperator::LogicalAnd || (op->op == BinaryOperator::BinaryAnd && widthOf(expr) == 1))) {
            require(op->left());
            require(op->right());
        } else if (widthOf(expr) == 1) {
            assertAlias(root, namedSignal(expr.unwrapImplicitConversions()), 0);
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
        if (const auto value = literalBit(expr, bit))
            return *value == 0;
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
        const auto* owner = sig ? declaringFrame(frame, *sig) : nullptr;
        return owner && sig->exact && !sig->stride &&
               zeroBit(*owner, *sig->signal(), sig->bits.lo + bit, depth + 1, required);
    }

    const InstanceFrame* declaringFrame(const InstanceFrame& frame, const SignalBits& signal) {
        return signal.symbol ? &frame : frameOf(ownerOf(*signal.external), frames);
    }

    // The final value of a priority grant does not constrain an earlier
    // value sampled by another assignment within the same block.
    static bool readsIntermediate(const Stmt& block, const Symbol& symbol) {
        std::vector<AssignInfo> writes;
        collectAssignments(block, writes);
        bool overwritten = false;
        for (auto it = writes.rbegin(); it != writes.rend(); ++it) {
            const auto target = signalBits(*it->target);
            overwritten |= target && target->signal() == &symbol;
            if (!overwritten && !it->in_loop)
                continue;
            if (std::ranges::any_of(connectionReads(*it, {}).reads,
                                    [&](const SignalBits& r) { return r.signal() == &symbol; }))
                return true;
        }
        return false;
    }

    // Even always_comb can leave a latch when a conditional assignment
    // has no default. Check that a default covers the entire fragment.
    static bool current(const Driver& driver, const std::vector<Driver>& drivers) {
        if (driver.continuous)
            return true;
        return driver.block && std::ranges::any_of(drivers, [&](const Driver& d) {
                   return d.block == driver.block && d.unconditional && d.exact && !d.target_expr &&
                          d.target.lo <= driver.target.lo && d.target.hi >= driver.target.hi;
               });
    }

    bool zeroBit(const InstanceFrame& frame, const Symbol& symbol, int64_t bit, int depth, bool required) {
        if (depth > 64 || --budget < 0)
            return false;
        if (!cache.contains(&frame.inst))
            cache.emplace(&frame.inst, collectInstanceFacts(frame.inst));
        const auto& facts = cache.at(&frame.inst);
        if (facts.inouts.contains(&symbol))
            return false;
        if (const auto* net = symbol.as_if<slang::ast::NetSymbol>(); net && net->getDelay())
            return false;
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
        const auto* from = &frame; // the instance with the block
        bool defaultZero = false;
        for (const auto& d : found->second) {
            if (bit < d.target.lo || bit >= d.target.hi)
                continue;
            if (!d.exact || d.target_expr || !d.flop_path.empty() || (d.logic && !d.block))
                return false;
            const auto lane = bit - d.target.lo + d.offset;
            if (!block && d.writer)
                from = frameOf(d.writer, frames);
            if (d.child) {
                const InstanceFrame child{*d.child, from->path + d.child_path, from};
                return unique && zeroBit(child, *d.port, lane, depth + 1, required);
            }
            if (!d.value || !current(d, found->second))
                return false;
            if (unique && !d.choice && !d.loop)
                return zero(*from, *d.value, lane, depth + 1, required);
            if (!d.block || (block && block != d.block) || (!block && readsIntermediate(*d.block, symbol)))
                return false;
            block = d.block;
            if (zero(*from, *d.value, lane, depth + 1, false)) {
                defaultZero |= !d.choice && !d.loop;
            } else {
                if (!required || !d.choice || candidates.size() >= maxAlternatives)
                    return false;
                const auto selected = arms.find({from->path, d.choice});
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
            arms.emplace(std::make_pair(from->path, live->choice), live->arm);
            return zero(*from, *live->value, lane, depth + 1, true);
        } else {
            // A priority loop copies a packed request as a unit. A row
            // with a zero write bit cannot win a write. Keep every grant.
            const auto row = signalBits(live->value->unwrapImplicitConversions());
            const auto* owner = row ? declaringFrame(*from, *row) : nullptr;
            if (owner && row->stride && row->exact && row->stride == live->width &&
                row->bits.hi - row->bits.lo == row->stride && lane < row->stride) {
                for (int64_t i = 0; i < row->count; ++i) {
                    auto bits = shifted(row->bits, row->rowOffset(i));
                    if (zeroBit(*owner, *row->signal(), bits.lo + lane, depth + 1, false))
                        blockedRows[{from->path, live}].push_back(bits);
                }
            }
        }
        return false;
    }

    bool excluded(const InstanceFrame& frame, const Driver& driver, const std::vector<Driver>& drivers) const {
        if (!driver.choice || driver.loop)
            return false;
        const auto selected = arms.find({frame.path, driver.choice});
        return selected != arms.end() && selected->second != driver.arm && current(driver, drivers);
    }

    // An asserted guard is already traced separately as a control.
    const Expr* simplify(const InstanceFrame& frame, const Expr& expr) const {
        using namespace slang::ast;
        const auto found = high.find(frame.path);
        if (found == high.end())
            return nullptr;
        auto asserted = [&](const Expr& arg) {
            return widthOf(arg) == 1 && found->second.contains(namedSignal(arg.unwrapImplicitConversions()));
        };
        if (const auto* mux = expr.as_if<ConditionalExpression>(); mux && mux->conditions.size() == 1 &&
                                                                   !mux->conditions.front().pattern &&
                                                                   asserted(*mux->conditions.front().expr))
            return &mux->left();
        if (const auto* op = expr.as_if<BinaryExpression>();
            op && (op->op == BinaryOperator::LogicalOr || (op->op == BinaryOperator::BinaryOr && widthOf(expr) == 1))) {
            if (asserted(op->left()))
                return &op->left();
            if (asserted(op->right()))
                return &op->right();
        }
        return nullptr;
    }
};

// Retain the original gate in the witness. Only the selected operand
// contributes to the write, but an inactive route can still mask an edge.
void routeWriteReads(const slang::ast::Expression& expr, const slang::ast::Expression* selected, BitRange bits,
                     Projection via, const ReadSink& push) {
    if (!selected) {
        routeReads(expr, bits, via, push);
        return;
    }
    auto blocked = via;
    blocked.inactive = true;
    routeReads(expr, bits, blocked, push);
    const auto* mux = expr.as_if<slang::ast::ConditionalExpression>();
    const auto* guard = selected;
    if (mux)
        guard = mux->conditions.front().expr;
    routeReads(*selected, bits, via, [&](SignalBits read, Projection path) {
        path.write_guard = namedSignal(guard->unwrapImplicitConversions());
        push(std::move(read), path);
    });
}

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

// Whether anything in the instance or below it drives its inout port.
bool drives(InstanceFactsCache& cache, const slang::ast::InstanceSymbol& inst, const slang::ast::ValueSymbol& port) {
    const auto& facts = factsOf(cache, inst);
    const auto drivers = facts.drivers.find(&port);
    return drivers != facts.drivers.end() && std::ranges::any_of(drivers->second, [&](const Driver& d) {
               return !d.both_ways || drives(cache, *d.child, *d.port);
           });
}

// From `ff` on, the first flop of its path that is a part of `symbol` and that `block` writes. The
// path of a variable of an always block can be that of another register, and two blocks can write
// one register.
FFNode* sameFlop(FFNode* ff, const slang::ast::ValueSymbol* symbol,
                 const slang::ast::ProceduralBlockSymbol* block = nullptr) {
    while (ff && ((symbol && ff->variable && ff->variable != symbol) || (block && ff->block && ff->block != block)))
        ff = ff->same_path;
    return ff;
}

FFNode* flopAt(const std::unordered_map<std::string, FFNode*>& flops, const std::string& path,
               const slang::ast::ValueSymbol* symbol, const slang::ast::ProceduralBlockSymbol* block = nullptr) {
    const auto it = flops.find(path);
    return sameFlop(it == flops.end() ? nullptr : it->second, symbol, block);
}

// The bit of its variable that would be bit 0 of the flop if the part with bit `lo` went on down to there.
int64_t startOf(const FFNode& ff, int64_t lo) {
    int64_t skipped = 0, end = 0;
    for (const auto& [first, last] : ff.parts) {
        skipped += first - end;
        if (lo < last)
            break;
        end = last;
    }
    return skipped;
}

// Translate rows once, before repeating the RHS routes. For a sliced
// writer, mem[idx][2:1] packs [1,3) and [5,7) into four local FF bits.
bool packRows(SignalBits& target, const FFNode& ff) {
    if (ff.parts.empty())
        return true;
    auto part = ff.parts.begin();
    int64_t base = 0, first = 0;
    std::vector<int64_t> offsets;
    offsets.reserve(target.count);
    for (int64_t i = 0; i < target.count; ++i) {
        const auto row = shifted(target.bits, target.rowOffset(i));
        while (part != ff.parts.end() && part->second <= row.lo) {
            base += part->second - part->first;
            ++part;
        }
        if (part == ff.parts.end() || row.lo < part->first || row.hi > part->second)
            return false;
        const auto local = base + row.lo - part->first;
        if (!i)
            first = local;
        offsets.push_back(local - first);
    }
    target.offsets = std::move(offsets);
    return true;
}

// Whether nothing but `ff` drives the signal, which `facts` are of the instance of.
bool onlyFlop(const InstanceFacts& facts, const slang::ast::ValueSymbol& symbol, FFNode* ff,
              const std::unordered_map<std::string, FFNode*>& flops) {
    const auto drivers = facts.drivers.find(&symbol);
    return flopAt(flops, ff->hier_path, &symbol) == ff && !sameFlop(ff->same_path, &symbol) &&
           !facts.opaque.contains(&symbol) &&
           (drivers == facts.drivers.end() || std::ranges::all_of(drivers->second, [&](const Driver& d) {
                return d.flop_block && sameFlop(ff, &symbol, d.flop_block) == ff;
            }));
}

// Resolves signals through the instance hierarchy, depth first on a stack of
// its own, so a long chain of assigns does not deepen the call stack. Each
// (instance, signal, bits) is resolved once per run and kept. The signals of
// a combinational loop have the same sources: they take the feed of the first
// one, which has it once the loop is done (Tarjan's strongly connected
// components). When it traces bits, a resolution stops taking up new signals
// after TraceGap::maxExpansions; what it found before is kept as final.
class HierarchyWalk {
public:
    HierarchyWalk(const std::unordered_map<std::string, FFNode*>& output_map, WalkMemo& memo, InstanceFactsCache& facts,
                  const WriteConditions* write = nullptr)
        : output_map_(output_map), memo_(memo), facts_(facts), write_(write) {}

    Feed trace(const InstanceFrame& frame, const SignalBits& signal, Projection via = {.positional = true}) {
        return resolve(frame, signal, via);
    }

    bool isRetry() const { return g_extended && &memo_ == &g_extended->selector_retry; }
    const WriteConditions* conditions() const { return write_; }
    bool selectedInput() const { return selectedInput_; }
    static constexpr int maxSplitDepth = 6;

    // Resolve crowded output muxes in slices. Feed storage stays in the
    // existing memo and all slices share the walk's expansion budget.
    void traceOutput(const InstanceFrame& frame, const SignalBits& read, auto&& consume) {
        auto split = [&](auto&& self, SignalBits slice, int depth) -> void {
            const auto feed = trace(frame, slice);
            const auto span = slice.bits.hi - slice.bits.lo;
            if ((feed.incomplete.issues & TraceGap::origins) && span > 1 && !slice.uncertainSelection() &&
                depth < maxSplitDepth && expansions_ < TraceGap::maxExpansions) {
                auto upper = slice;
                upper.bits.lo = slice.bits.hi = slice.bits.lo + span / 2;
                self(self, slice, depth + 1);
                self(self, upper, depth + 1);
                return;
            }
            consume(slice, feed);
        };
        split(split, read, 0);
    }

    // Calls `found` for the register bits behind a signal that trace() can leave out, without where they end up. It
    // enters no signal of `visited`.
    template <typename Found>
    void reach(const InstanceFrame& frame, const SignalBits& signal, std::unordered_set<std::string>& visited,
               const Found& found) {
        visitAll({{&frame, signal}}, visited, std::numeric_limits<size_t>::max(),
                 [&](const Origin& origin, bool inactive) {
                     if (!inactive)
                         found(origin);
                 });
    }

    // Inspect both the excluded and surviving routes.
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
            const auto* selected = write_->simplify(write_->root, *guard);
            selectedInput_ |= selected != nullptr;
            routeWriteReads(*guard, selected, {}, {}, push);
        }
        std::unordered_set<std::string> visited;
        std::unordered_set<FFNode*> blocked, live;
        if (!visitAll(std::move(todo), visited, 4096,
                      [&](const Origin& origin, bool inactive) { (inactive ? blocked : live).insert(origin.ff); })) {
            selectedInput_ = false;
            return {};
        }
        for (auto* ff : live)
            blocked.erase(ff);
        return blocked;
    }

private:
    static constexpr size_t kNoLoop = std::numeric_limits<size_t>::max();

    // A signal to resolve for the one being resolved, and whether logic lies
    // between the two.
    struct Pending {
        const InstanceFrame* frame;
        SignalBits signal;
        bool logic = false;
        Projection via;
        slang::SourceLocation site;
        std::string_view transfer;
        bool variable_target = false;
        bool local_read = false;
        const ReachingStores* stores = nullptr;
        bool prior_value = false;
    };

    // A signal being resolved: what it found so far and what is left.
    struct Task {
        std::string key;
        std::string name;
        Feed feed;
        std::vector<Pending> pending;
        size_t next = 0;
        size_t index = 0;
        size_t low = kNoLoop; // the first visited of the signals without a final feed that it reaches
        size_t loop = 0;      // how many of loop_ are not on a loop with it
    };
    using Stack = slang::SmallVector<Task, 2>;

    // Visits the signals that feed those in `todo`. A loop (for example a prefix arbiter) can prevent exact bit
    // projection, but reachability only needs to visit each signal slice once per state. False beyond the limit.
    template <typename Found>
    bool visitAll(std::vector<Pending> todo, std::unordered_set<std::string>& visited, size_t limit,
                  const Found& found) {
        while (!todo.empty()) {
            const auto here = std::move(todo.back());
            todo.pop_back();
            auto key = keyOf(here);
            key += here.via.inactive ? '0' : '1';
            if (!visited.insert(std::move(key)).second)
                continue;
            if (visited.size() > limit)
                return false;
            Task task;
            expand(here, task);
            for (const auto& origin : task.feed.origins)
                if (origin.ff)
                    found(origin, here.via.inactive);
            for (auto& step : task.pending) {
                step.via.inactive |= here.via.inactive;
                todo.push_back(std::move(step));
            }
        }
        return true;
    }

    static std::string keyOf(const Pending& pending) {
        const auto& signal = pending.signal;
        std::string key = pending.frame->path;
        if (pending.stores) {
            key += '\n';
            key += std::to_string(reinterpret_cast<std::uintptr_t>(pending.stores));
        }
        key += '\n';
        if (!signal.symbol)
            key += '@';
        key += std::to_string(reinterpret_cast<std::uintptr_t>(signal.symbol ? signal.symbol : signal.external));
        key += '\n';
        key += std::to_string(signal.bits.lo);
        key += ':';
        key += std::to_string(signal.bits.hi);
        if (signal.below)
            key += '-';
        if (signal.word_read) {
            key += '*';
            key += std::to_string(signal.word_read.shift);
            key += ':';
            key += std::to_string(signal.word_read.power);
        }
        if (signal.row_mask) {
            key += '#';
            key += std::to_string(signal.row_mask);
            key += ':';
            key += std::to_string(signal.row_value);
        }
        if (signal.column_hi) {
            key += '/';
            key += std::to_string(signal.column_lo);
            key += ':';
            key += std::to_string(signal.column_hi);
        }
        if (pending.prior_value)
            key += '~';
        return key;
    }

    void acceptRoutes(Feed& into, const Feed& cached, const Stack& stack) {
        if (stack.empty()) {
            into.scalar = cached.scalar;
            into.incomplete = cached.incomplete;
            into.missing_sources = cached.mayOmitSources();
            into.extra_row_groups = cached.extra_row_groups;
            into.logic = cached.logic;
            into.ambiguous_driver = cached.ambiguous_driver;
            into.undriven = cached.undriven;
            into.shared = &cached.routes();
            into.suffix = cached.suffix;
            into.projected = cached.projected;
            into.parts = cached.parts;
            return;
        }
        if (isRetry() && cached.incomplete) {
            into.incomplete.merge(cached.incomplete);
            return;
        }
        const auto& parent = stack.back();
        const auto& step = parent.pending[parent.next - 1];
        into.scalar = parent.pending.size() == 1 ? compose(into.scalar, cached.scalar) : ScalarPath::Unknown;
        auto* paths = g_extended->paths;
        LogicPaths::Id hop = 0;
        if (paths && !step.via.inactive && !cached.routes().empty()) {
            auto op = step.transfer.empty() ? step.via.operation : step.transfer;
            if (op.empty() && (step.logic || step.via.logic))
                op = "logic";
            const bool possible = step.signal.uncertainSelection() || step.variable_target;
            hop = parent.name.empty() ? LogicPaths::missing
                                      : recordStep(*paths, parent.name, op, step.site, step.via, possible);
        }
        project(into, cached, step.signal.bits, step.via, parent.pending.size() == 1, paths, hop, step.site, isRetry());
    }

    Feed resolve(const InstanceFrame& frame, const SignalBits& signal, Projection via) {
        Feed result;
        size_t result_low = kNoLoop;
        Stack stack;
        visit(Pending{&frame, signal, false, via}, result, result_low, stack);
        while (!stack.empty()) {
            auto& task = stack.back();
            // An incomplete retry cannot replace the original sample.
            if (isRetry() && task.feed.incomplete) {
                const auto gap = task.feed.incomplete;
                task.feed = {};
                task.feed.incomplete = gap;
                task.next = task.pending.size();
            }
            if (task.next < task.pending.size()) {
                const auto pending = task.pending[task.next++];
                visit(pending, task.feed, task.low, stack);
                continue;
            }
            Task done = std::move(task);
            stack.pop_back();
            Feed& into = stack.empty() ? result : stack.back().feed;
            size_t& into_low = stack.empty() ? result_low : stack.back().low;
            const bool looped = done.low < done.index;
            auto& entry = memo_.at(done.key);
            if (tracing()) {
                if (looped)
                    done.feed.incomplete.merge({TraceGap::feedback, {}});
                if (done.pending.size() > 1)
                    coalesce(done.feed, g_extended->paths, isRetry());
                // Projection can reserve a full cone for just one surviving lane.
                // Completed entries never append routes again.
                done.feed.origins.shrink_to_fit();
                entry.feed = std::move(done.feed);
                entry.done = true;
                acceptRoutes(into, entry.feed, stack);
                continue;
            }
            const bool logic = !stack.empty() && stack.back().pending[stack.back().next - 1].logic;
            addFeed(into, done.feed, logic);
            if (looped) {
                loop_.push_back(&entry);
                into_low = std::min(into_low, done.low);
                into.logic |= logic || done.feed.logic; // what the loop finds later passes it as well
            } else {
                entry.feed = std::move(done.feed);
                entry.done = true;
                for (; loop_.size() > done.loop; loop_.pop_back()) {
                    loop_.back()->first = &entry;
                    loop_.back()->done = true;
                }
            }
        }
        return result;
    }

    // Takes up `pending` for the signal whose feed is `into`: a kept
    // resolution, a loop back to a signal still being resolved, or a new
    // task on the stack.
    void visit(const Pending& pending, Feed& into, size_t& into_low, Stack& stack) {
        auto key = keyOf(pending);
        // A reduction consumes the selected bits together. Preserve each
        // source lane and role, but avoid charging it once per intermediate
        // result. Positional readers of the same net need a separate entry.
        const auto bits = pending.signal.bits;
        const bool fold = tracing() && !pending.via.positional && !pending.via.broadcast &&
                          !pending.signal.uncertainSelection() && bits.hi != kAllBits && bits.hi - bits.lo > 1;
        if (fold)
            key += '*';
        // The retry only needs to rebuild the overflowing cone.
        if (isRetry()) {
            const auto base = g_extended->memo.find(key);
            // A retry collapses split RAM reads before they can displace another launch point.
            if (base != g_extended->memo.end() && base->second.done && !base->second.feed.incomplete &&
                !base->second.feed.extra_row_groups) {
                acceptRoutes(into, base->second.feed, stack);
                return;
            }
        }
        if (const auto found = memo_.find(key); found != memo_.end()) {
            const auto& entry = found->second;
            if (!entry.done) {
                if (tracing() && pending.local_read && g_extended->ordered.resolved(*pending.signal.symbol))
                    return;
                into.incomplete.merge({TraceGap::feedback, pending.site});
                into.logic |= pending.logic && !tracing();
                into_low = std::min(into_low, entry.index);
            } else if (tracing())
                acceptRoutes(into, entry.feed, stack);
            else
                addFeed(into, (entry.first ? *entry.first : entry).feed, pending.logic);
            return;
        }
        if (tracing() && expansions_ >= TraceGap::maxExpansions) {
            into.incomplete.merge({TraceGap::traversal, pending.site});
            return;
        }
        // Growing the stack can invalidate into and into_low. The caller copied pending.
        auto& task = stack.emplace_back();
        task.index = memo_[key].index = ++expansions_;
        task.loop = loop_.size();
        task.key = std::move(key);
        expand(pending, task);
        if (fold) {
            for (auto& step : task.pending) {
                step.via.output = bits;
                step.via.positional = step.via.broadcast = false;
            }
        }
    }

    bool tracing() const { return g_extended && (write_ || &memo_ == &g_extended->memo || isRetry()); }

    // Local lookups need no frame storage. Pending steps keep pointers across deque growth.
    std::deque<InstanceFrame>& frames() {
        if (!frames_)
            frames_.emplace();
        return *frames_;
    }

    using RowMasks = slang::SmallVector<svlens::IndexMask, 2>;
    static bool overlap(svlens::IndexMask a, svlens::IndexMask b) { return !((a.value ^ b.value) & a.fixed & b.fixed); }

    // The launch FF is shared. Give a row to only one mask, or duplicate
    // routes can look like reconvergence. Visit larger sets first so a
    // contained write vanishes without splitting its enclosing write.
    static bool disjointRows(RowMasks& matches, size_t budget) {
        std::ranges::sort(matches, {}, [](auto m) { return std::tuple{std::popcount(m.fixed), m.fixed, m.value}; });
        RowMasks taken;
        for (auto rows : matches) {
            RowMasks pending{rows};
            for (auto covered : taken) {
                for (size_t i = pending.size(); i != 0; --i) {
                    auto part = pending[i - 1];
                    if (!overlap(part, covered))
                        continue;
                    pending[i - 1] = pending.back();
                    pending.pop_back();
                    // Keep the branch differing at the first unmatched
                    // bit. Only the equal branch can still overlap.
                    for (auto bits = covered.fixed & ~part.fixed; bits; bits &= bits - 1) {
                        if (taken.size() + pending.size() >= budget)
                            return false;
                        const auto bit = uint64_t{1} << std::countr_zero(bits);
                        part.fixed |= bit;
                        part.value |= covered.value & bit;
                        pending.push_back({part.fixed, part.value ^ bit});
                    }
                }
                if (pending.empty())
                    break;
            }
            if (taken.size() + pending.size() > budget)
                return false;
            taken.append_range(pending);
        }
        matches = std::move(taken);
        return true;
    }

    enum class RowResult { Original, Projected, Overflow };

    RowResult writerGroup(Feed& feed, FFNode* ff, BitRange bits, const SignalBits& read, int64_t stride,
                          const std::vector<MemoryAccess>& writes, bool folded, int64_t column, uint64_t freeBits,
                          uint64_t address, int64_t budget) {
        const auto range = ff->variable->getType().getFixedRange();
        RowMasks matches;
        bool shared = false;
        for (const auto& write : writes) {
            if (((address ^ write.rows.value) & ~freeBits & write.rows.fixed) || column < write.columns.lo ||
                column >= write.columns.hi)
                continue;
            const svlens::IndexMask rows{~freeBits | write.rows.fixed, address | write.rows.value};
            if (int64_t(matches.size()) >= budget)
                return RowResult::Overflow;
            shared = shared || std::ranges::any_of(matches, [&](auto other) { return overlap(rows, other); });
            matches.push_back(rows);
        }
        if (shared) {
            if (!disjointRows(matches, size_t(budget)))
                return RowResult::Overflow;
            // A disjoint cover of the entire read needs no extra paths.
            if (folded) {
                uint64_t total = 0;
                for (auto rows : matches)
                    total += uint64_t{1} << std::popcount(~rows.fixed);
                if (total == (uint64_t{1} << std::popcount(freeBits)))
                    return RowResult::Original;
            }
        }
        if (matches.empty()) {
            auto& origin = feed.origins.emplace_back(Origin{ff, nullptr, bits, bits});
            origin.inactive = true;
            origin.word_read = read.word_read;
            return RowResult::Projected;
        }
        // Complementary port masks can describe the original route.
        if (matches.size() == 2 && matches[0].fixed == matches[1].fixed) {
            const auto bit = matches[0].value ^ matches[1].value;
            if (std::has_single_bit(bit)) {
                matches[0].fixed &= ~bit;
                matches[0].value &= ~bit;
                matches.pop_back();
            }
        }
        if (folded && matches.size() == 1 && matches[0].fixed == ~freeBits)
            return RowResult::Original;

        if (isRetry())
            budget = 1;
        const auto start = feed.origins.size();
        for (const auto& rows : matches) {
            SignalBits pins;
            pins.bits = {0, ff->bitSpan()};
            pins.foldAddresses(range, stride, rows);
            if (!pins.exact || pins.count > budget || feed.origins.size() + pins.count > TraceGap::maxOrigins) {
                // Never publish part of a write union. The caller keeps
                // the original conservative projection in this case.
                feed.origins.resize(start);
                return RowResult::Overflow;
            }
            budget -= pins.count;
            for (int64_t i = 0; i < pins.count; ++i) {
                const auto lo = pins.bits.lo + pins.rowOffset(i) + column;
                auto& origin = feed.origins.emplace_back(Origin{ff, nullptr, {lo, lo + 1}, bits, folded});
                origin.word_read = pins.word_read;
            }
        }
        feed.extra_row_groups |= feed.origins.size() - start > 1;
        return RowResult::Projected;
    }

    // Each folded read group covers only one run of free address bits.
    // Other free bits have already been selected by the current packed row.
    // Share the existing row budget across all these groups.
    bool writerColumn(Feed& feed, FFNode* ff, BitRange bits, const SignalBits& read, int64_t stride,
                      const std::vector<MemoryAccess>& writes) {
        const bool folded = read.word_read && bits.hi == bits.lo + 1 && bits == read.bits;
        const bool widened = !read.exact && read.column_hi == read.column_lo + 1 && bits == BitRange{0, ff->bitSpan()};
        if ((!folded && !widened) || ff->storage_depth <= kMaxIndexedRows || ff->bitSpan() % ff->storage_depth ||
            ff->bitSpan() / ff->storage_depth != stride)
            return false;
        const auto range = ff->variable->getType().getFixedRange();
        const int64_t column = folded ? bits.lo % stride : read.column_lo;
        uint64_t freeBits = ~read.row_mask, address = read.row_value;
        int64_t budget = kMaxIndexedRows;
        if (folded) {
            const auto run = read.word_read;
            if (run.shift + run.power > 32)
                return false;
            const auto group = ((uint64_t{1} << run.power) - 1) << run.shift;
            const auto offset = bits.lo / stride;
            const auto row = uint64_t(range.right + (range.isLittleEndian() ? offset : -offset));
            if ((group & freeBits) != group || (row & read.row_mask) != read.row_value ||
                (row & group) != (range.isLittleEndian() ? 0 : group))
                return false;
            budget >>= std::popcount(freeBits ^ group);
            freeBits = group;
            address = row & ~group;
        }

        const auto result =
            writerGroup(feed, ff, bits, read, stride, writes, folded, column, freeBits, address, budget);
        if (result != RowResult::Overflow || !folded || isRetry() || budget <= 0 || budget == kMaxIndexedRows)
            return result == RowResult::Projected;

        // Only an overflowing share pays for checking the entire read.
        // The same column can use different address masks in other reads.
        auto [it, fresh] = g_extended->read_fits.try_emplace(
            std::tuple{ff, column, read.word_read, read.row_mask, read.row_value}, false);
        Feed scratch;
        auto project = [&](uint64_t base) {
            scratch.origins.clear();
            return writerGroup(scratch, ff, bits, read, stride, writes, true, column, freeBits, base, kMaxIndexedRows);
        };
        if (fresh) {
            const uint64_t outer = uint64_t(~read.row_mask) & ~freeBits;
            size_t total = 0;
            for (auto choice = outer;; choice = (choice - 1) & outer) {
                if (project(read.row_value | choice) == RowResult::Overflow)
                    return false;
                // Inactive and unchanged groups still need one slot.
                total += std::max<size_t>(1, scratch.origins.size());
                if (total > kMaxIndexedRows)
                    return false;
                if (!choice)
                    break;
            }
            it->second = true;
        }
        if (!it->second || project(address) != RowResult::Projected || scratch.origins.empty() ||
            scratch.origins.front().inactive)
            return false;

        // Keep the established origin through tracing. Applying larger
        // groups now could push another input past the origin limit.
        auto& lanes = g_extended->refined_rows[{ff, bits.lo, read.word_read}];
        if (lanes.empty())
            for (const auto& pin : scratch.origins)
                lanes.emplace_back(int(pin.source.lo), pin.word_read);
        auto& origin = feed.origins.emplace_back(Origin{ff, nullptr, bits, bits});
        origin.word_read = read.word_read;
        origin.refine = true;
        return true;
    }

    void addFlop(Feed& feed, FFNode* ff, BitRange bits, int64_t base, const SignalBits& read) {
        if (!tracing()) {
            if (std::find(feed.flops.begin(), feed.flops.end(), ff) == feed.flops.end())
                feed.flops.push_back(ff);
            return;
        }
        auto add = [&](BitRange part, bool inactive = false) {
            if (part.empty())
                return;
            auto& origin = feed.origins.emplace_back(Origin{ff, nullptr, shifted(part, -base), part});
            origin.word_read = read.word_read;
            origin.inactive = inactive;
        };
        const auto found = g_extended->writes.find(ff);
        if (found == g_extended->writes.end() || read.signal() != ff->variable || bits.empty()) {
            add(bits);
            return;
        }
        // A widened read still has to overlap both coordinates of one
        // write. A narrower projection can also discard just the dead
        // columns while preserving active uses of this FF elsewhere.
        const auto stride = widthOf(ff->variable->getType().getArrayElementType());
        if (!base && read.row_mask && writerColumn(feed, ff, bits, read, stride, found->second))
            return;
        const bool single = bits.lo / stride == (bits.hi - 1) / stride;
        const auto row = bits.lo / stride * stride;
        const BitRange wanted = read.column_hi ? BitRange{read.column_lo, read.column_hi} : BitRange{0, stride};
        std::vector<BitRange> live;
        for (const auto& write : found->second) {
            if ((read.row_value ^ write.rows.value) & read.row_mask & write.rows.fixed)
                continue;
            const auto columns = intersect(wanted, write.columns);
            if (columns.empty())
                continue;
            if (!single) {
                add(bits);
                return;
            }
            const auto hit = intersect(bits, shifted(columns, row));
            if (hit == bits) {
                add(bits);
                return;
            }
            if (!hit.empty())
                live.push_back(hit);
        }
        auto cursor = bits.lo;
        for (const auto& hit : merged(std::move(live))) {
            add({cursor, hit.lo}, true);
            add(hit);
            cursor = hit.hi;
        }
        add({cursor, bits.hi}, true);
    }

    // A held address can have been selected before the write. Trace it
    // without the current guard, even if another input uses the same mux now.
    void expand(const Pending& pending, Task& task) {
        const auto* write = write_;
        if (write) {
            const auto* net = pending.signal.signal()->as_if<slang::ast::NetSymbol>();
            if (pending.prior_value || (net && net->getDelay()))
                write = nullptr;
        }
        expand(*pending.frame, pending.signal, task, write, pending.stores);
        if (write_ && !write)
            for (auto& step : task.pending)
                step.prior_value = true;
    }

    // The flop `signal` is, or the signals feeding it.
    void expand(const InstanceFrame& frame, const SignalBits& signal, Task& task, const WriteConditions* write,
                const ReachingStores* stores = nullptr) {
        if (!signal.symbol) {
            if (const auto* owner = signal.external ? frameOf(ownerOf(*signal.external), frames()) : nullptr) {
                auto local = signal;
                local.symbol = std::exchange(local.external, nullptr);
                expand(*owner, local, task, write);
            }
            return;
        }
        const auto& symbol = *signal.symbol;
        const auto& facts = factsOf(facts_, frame.inst);
        // The generate scope declaring the signal; none: not of this instance.
        auto declared = facts.scope_paths.end();
        for (const auto* scope = symbol.getParentScope(); scope && declared == facts.scope_paths.end();
             scope = scope->asSymbol().getParentScope())
            declared = facts.scope_paths.find(scope);
        if (declared == facts.scope_paths.end()) {
            // A nested module names the signals of the module around it.
            if (const auto* owner = ownerOf(symbol); owner && owner != &frame.inst)
                expand(*frameOf(owner, frames()), signal, task, write);
            else
                task.feed.undriven = {signal.bits}; // a variable of a package
            return;
        }
        const auto* net = symbol.as_if<slang::ast::NetSymbol>();
        const bool isSupply = net && (net->netType.netKind == slang::ast::NetType::Supply0 ||
                                      net->netType.netKind == slang::ast::NetType::Supply1);
        const bool scalar = tracing() && symbol.getType().isScalar() && !facts.opaque.contains(&symbol) &&
                            (!net || (net->netType.netKind == slang::ast::NetType::Wire && !net->getDelay()));
        const auto drivers = facts.drivers.find(&symbol);
        const auto wired = [&](bool shared) {
            return drivers != facts.drivers.end() && std::ranges::any_of(drivers->second, [&](const Driver& d) {
                       return d.flop_path.empty() && d.shared == shared;
                   });
        };
        auto signalName = frame.path + declared->second + "." + std::string(symbol.name);
        auto* flop = flopAt(output_map_, signalName, &symbol);
        if (tracing() && g_extended->paths)
            task.name = std::move(signalName);
        // Two always blocks can write one register, the second of them only a part of it.
        const bool partly =
            flop && drivers != facts.drivers.end() && std::ranges::any_of(drivers->second, [&](const Driver& d) {
                return d.flop_block && !sameFlop(flop, &symbol, d.flop_block);
            });
        const bool several = partly || (flop && sameFlop(flop->same_path, &symbol));
        const auto writesAll = [&] {
            for (const auto* ff = flop; ff; ff = sameFlop(ff->same_path, &symbol))
                if (std::ranges::any_of(ff->targets, [](const slang::ast::Expression* target) {
                        return target->kind == slang::ast::ExpressionKind::NamedValue;
                    }))
                    return true;
            return false;
        };
        // An assign can drive the first entry of an array whose other entries are flops. The drivers tell
        // who writes each entry, except for the writes of flops to all of them.
        if (flop && (wired(false) || (several && !writesAll())))
            flop = nullptr;
        const auto flopOf = [&](const Driver& d) -> FFNode* {
            return d.flop_path.empty()
                       ? nullptr
                       : flopAt(output_map_, d.writer ? d.flop_path : frame.path + d.flop_path, &symbol, d.flop_block);
        };
        // `st <= '0` makes a flop of all of st, but the field of `st.a <= x` is in a flop of its own. So is the bit of
        // `s[0] <= x` next to `s[1:0] <= '0`.
        const auto holdsData = [](const FFNode& ff) { return !ff.fanin_populated || !ff.fanin_signals.empty(); };
        const auto isPart = [&](const FFNode* part, const FFNode& of) {
            return part && part->hier_path != of.hier_path &&
                   (holdsData(*part) || part->hier_path.starts_with(of.hier_path));
        };
        const bool split =
            flop && !several && !holdsData(*flop) && drivers != facts.drivers.end() &&
            std::ranges::any_of(drivers->second, [&](const Driver& d) { return isPart(flopOf(d), *flop); });
        if (flop && !split) {
            if (scalar && onlyFlop(facts, symbol, flop, output_map_) && !facts.inputs.contains(&symbol))
                task.feed.scalar = ScalarPath::Wire;
            for (auto* ff = flop; ff; ff = sameFlop(ff->same_path, &symbol))
                addFlop(task.feed, ff, signal.bits, 0, signal);
            if (!wired(true) && !partly)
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
        bool inout = false; // a pin of the top module
        if (tracing() && !frame.parent) {
            const auto port = g_extended->ports.find(&symbol);
            if (port != g_extended->ports.end() && port->second.input) {
                task.feed.logic |= facts.drivers.contains(&symbol);
                task.feed.origins.push_back(Origin{nullptr, &symbol, bits, bits});
                return;
            }
            inout = port != g_extended->ports.end() && port->second.inout;
        }

        // A port takes its connection in the instantiating scope.
        const auto takeConnection = [&](const slang::ast::Expression& connection) {
            if (tracing()) {
                if (scalar)
                    task.feed.scalar = scalarPath(connection);
                task.feed.logic |= !isWholeSignal(connection);
                const auto* selected = write && frame.parent ? write->simplify(*frame.parent, connection) : nullptr;
                selectedInput_ |= selected != nullptr;
                auto push = [&](SignalBits read, Projection via) {
                    task.pending.push_back({frame.parent, std::move(read), false, via, connection.sourceRange.start(),
                                            via.write_guard         ? displayOperation(connection, via)
                                            : via.operation.empty() ? "input port"
                                                                    : via.operation});
                };
                routeWriteReads(connection, selected, bits, {bits, true}, push);
                return;
            }
            std::vector<SignalBits> reads;
            bool logic = false;
            feedingBits(connection, bits, reads, logic);
            for (auto& read : reads)
                task.pending.push_back(Pending{frame.parent, std::move(read), logic});
        };
        // The net that an inout port is connected to has all drivers, those of this instance as well.
        if (const auto net = facts.inouts.find(&symbol); net != facts.inouts.end() && frame.parent && !signal.below)
            return takeConnection(*net->second);
        const auto input = facts.inputs.find(&symbol);
        std::vector<BitRange> driven;

        // A driven net takes the drivers of the bits read: child outputs,
        // assigns and combinational writes.
        if (drivers != facts.drivers.end()) {
            auto active = driversOf(drivers->second, facts.driver_index.at(&symbol), bits);
            if (!stores && !facts.local_reads.empty()) {
                const auto it = facts.local_reads.find({nullptr, &symbol});
                if (it != facts.local_reads.end())
                    stores = &it->second;
            }
            std::erase_if(active, [&](const Driver* d) {
                if (stores && stores->block && d->block == stores->block)
                    return std::ranges::find(stores->values, d->value) == stores->values.end();
                return d->both_ways && !drives(facts_, *d->child, *d->port);
            });
            // Even a constant driver can contend with a scalar alias without
            // leaving a second FF origin. Check only drivers of the bits read.
            if (tracing() && active.size() > 1)
                task.feed.ambiguous_driver = true;
            if (scalar && active.size() == 1 && active.front()->exact && !facts.inputs.contains(&symbol))
                task.feed.scalar = active.front()->scalar;
            std::vector<FFNode*> flops;
            for (const auto* driver : active) {
                flops.push_back(flopOf(*driver));
                driven.push_back(driver->target);
            }
            // The bits of `range` that `ff` has and no part of it.
            const auto addRest = [&](FFNode* ff, BitRange range, int64_t base) {
                std::vector<BitRange> parts;
                for (size_t i = 0; i < flops.size() && !holdsData(*ff); ++i)
                    if (isPart(flops[i], *ff))
                        parts.push_back(active[i]->target);
                for (const auto& rest : without(range, std::move(parts)))
                    addFlop(task.feed, ff, rest, base, signal);
            };
            if (split)
                addRest(flop, bits, 0);
            for (size_t i = 0; i < active.size(); ++i) {
                const auto* driver = active[i];
                if (!driver->flop_path.empty()) {
                    if (auto* ff = flops[i];
                        ff && !(flop && ff->hier_path == flop->hier_path) &&
                        std::find(task.feed.flops.begin(), task.feed.flops.end(), ff) == task.feed.flops.end())
                        addRest(ff, intersect(bits, driver->target),
                                driver->base + startOf(*ff, driver->target.lo - driver->base));
                    continue;
                }
                const auto& from = driver->writer ? *frameOf(driver->writer, frames()) : frame;
                const FixedIndices scope(driver->indices);
                // Another driver of some of the same bits makes a multiplexer.
                bool logic = driver->logic || !driver->exact;
                for (const auto* other : active)
                    logic |= other != driver && !intersect(intersect(driver->target, other->target), bits).empty();
                // A literal on this instance's select pin determines the same
                // live arm for both FF reachability and bit-level tracing.
                const auto* value = driver->value;
                if (value && from.parent && !driver->block && !driver->logic) {
                    if (const auto* arm = tiedMuxArm(*value, factsOf(facts_, from.inst)))
                        value = arm;
                }
                // Bit positions alone cannot prove a transparent alias. A
                // second constant driver or inversion can leave one origin.
                if (tracing())
                    task.feed.logic |= logic || driver->child || !value || !isWholeSignal(*value);
                const auto value_bits =
                    driver->exact ? shifted(intersect(bits, driver->target), driver->offset - driver->target.lo)
                                  : BitRange{driver->offset,
                                             driver->width == kAllBits ? kAllBits : driver->offset + driver->width};
                if (driver->child) {
                    const auto& child = frames().emplace_back(*driver->child, from.path + driver->child_path, &from);
                    const auto& type = driver->port->getType();
                    const auto width = widthOf(&type);
                    const auto target = intersect(bits, driver->target);
                    const auto direct = intersect(value_bits, {0, width});
                    if (!direct.empty()) {
                        SignalBits inner{driver->port, {}, direct};
                        inner.below = driver->both_ways;
                        task.pending.push_back(
                            {&child, std::move(inner), logic, {target, driver->exact}, driver->binding, "output port"});
                    }
                    if (value_bits.hi > width && width > 0 && type.isSigned() && !driver->both_ways) {
                        auto extension = target;
                        if (driver->exact)
                            extension.lo += std::max<int64_t>(0, width - value_bits.lo);
                        task.pending.push_back({&child,
                                                SignalBits{driver->port, {}, {width - 1, width}},
                                                logic,
                                                {extension, false},
                                                driver->binding,
                                                "output port"});
                    }
                    continue;
                }
                const auto reaching = [&](const slang::ast::Expression* expression,
                                          const SignalBits& read) -> const ReachingStores* {
                    if (!driver->block || facts.local_reads.empty() || &from != &frame)
                        return nullptr;
                    if (const auto it = facts.local_reads.find({expression, read.symbol});
                        it != facts.local_reads.end())
                        return &it->second;
                    // An unresolved local read must not inherit the value at block exit.
                    const auto last = facts.local_reads.find({nullptr, read.symbol});
                    static const ReachingStores unresolved{};
                    return last != facts.local_reads.end() && last->second.block == driver->block ? &unresolved
                                                                                                  : nullptr;
                };
                if (tracing()) {
                    const bool disabled = write && write->excluded(from, *driver, drivers->second);
                    const bool priorValue = write && !WriteConditions::current(*driver, drivers->second);
                    auto* expression = value;
                    auto push = [&](SignalBits read, Projection via) {
                        via.inactive |= disabled;
                        const auto op = expression == value                 ? displayOperation(*expression, via)
                                        : expression == driver->target_expr ? "index"
                                                                            : "if";
                        const bool local = driver->block && read.symbol == &symbol && &from == &frame;
                        const auto* prior = reaching(expression, read);
                        task.pending.push_back({&from, std::move(read), logic, via, expression->sourceRange.start(), op,
                                                driver->target_expr != nullptr, local, prior, priorValue});
                    };
                    const auto target = intersect(bits, driver->target);
                    std::vector<BitRange> overwritten;
                    if (stores && stores->sliced && driver->block == stores->block && driver->exact &&
                        active.size() <= kMaxIndexedRows) {
                        for (auto* later : std::span(active).subspan(i + 1)) {
                            if (later->block != driver->block || !later->unconditional || !later->exact ||
                                later->target_expr)
                                continue;
                            if (auto part = intersect(target, later->target); !part.empty())
                                overwritten.push_back(part);
                        }
                    }
                    const auto* selected = write && driver->continuous ? write->simplify(from, *value) : nullptr;
                    if (selected) {
                        selectedInput_ = true;
                        routeWriteReads(*value, selected, value_bits, {target, driver->exact}, push);
                    } else if (write && driver->loop && write->blockedRows.contains({from.path, driver})) {
                        const auto& blocked = write->blockedRows.at({from.path, driver});
                        routeReads(*value, value_bits, {target, driver->exact, false, {}, false, true},
                                   [&](SignalBits read, Projection via) {
                                       if (!via.control && read.stride) {
                                           for (auto row : blocked)
                                               if (row.lo <= read.bits.lo && row.hi >= read.bits.hi)
                                                   via.inactive = true;
                                       }
                                       push(std::move(read), via);
                                   });
                    } else if (!overwritten.empty()) {
                        // Preserve blocked reads for pruning even when every column is replaced.
                        const auto delta = driver->offset - driver->target.lo;
                        for (auto part : without(target, overwritten))
                            routeReads(*value, shifted(part, delta), {part, true}, push);
                        for (auto part : overwritten)
                            routeReads(*value, shifted(part, delta), {part, true, false, {}, true}, push);
                    } else
                        routeReads(*value, value_bits, {target, driver->exact}, push);
                    auto controls = [&](BitRange output, bool inactive) {
                        for (const auto* guard : driver->guards) {
                            expression = guard;
                            routeReads(*guard, {}, {output, false, true, "if", inactive}, push);
                        }
                        if (driver->target_expr) {
                            expression = driver->target_expr;
                            std::vector<SignalBits> indices;
                            collectIndexReads(*expression, indices);
                            for (auto& index : indices)
                                push(std::move(index), {output, false, true, "index", inactive});
                        }
                    };
                    if (!driver->target_expr && driver->guards.empty())
                        continue;
                    auto padding = fixedPadding(*driver, target, std::span(active).first(i));
                    padding.insert(padding.end(), overwritten.begin(), overwritten.end());
                    if (padding.empty()) {
                        controls(target, false);
                    } else {
                        for (auto part : padding)
                            controls(part, true);
                        for (auto part : without(target, padding))
                            controls(part, false);
                    }
                    continue;
                }
                std::vector<SignalBits> reads;
                auto enqueue = [&](const slang::ast::Expression* expression) {
                    for (auto& read : reads) {
                        const auto* prior = reaching(expression, read);
                        task.pending.push_back(
                            Pending{.frame = &from, .signal = std::move(read), .logic = logic, .stores = prior});
                    }
                    reads.clear();
                };
                feedingBits(*value, value_bits, reads, logic);
                enqueue(value);
                if (driver->target_expr) {
                    collectIndexReads(*driver->target_expr, reads);
                    enqueue(driver->target_expr);
                }
                for (const auto* guard : driver->guards) {
                    collectReads(*guard, reads);
                    enqueue(guard);
                }
            }
        }
        // A driver inside the module does not replace the parent, for an alias too is one.
        if (input != facts.inputs.end() && frame.parent)
            takeConnection(*input->second);
        else if (!flop && !isSupply)
            task.feed.undriven = inout ? std::vector{bits} : without(bits, std::move(driven));
    }

    const std::unordered_map<std::string, FFNode*>& output_map_;
    WalkMemo& memo_;
    InstanceFactsCache& facts_;
    const WriteConditions* write_;
    bool selectedInput_ = false;
    std::optional<std::deque<InstanceFrame>> frames_;
    std::vector<WalkEntry*> loop_; // the signals that wait for the first one of their loop
    size_t expansions_ = 0;
};

// A source must be blocked in every possible write. If any walk cannot
// prove an exclusion, keep all dependencies.
std::unordered_set<FFNode*> excludedWriteSources(const AssignInfo& assign, const std::vector<SignalBits>& reads,
                                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                                 std::optional<WriteConditions>& projection) {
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
        // Replaying an unchanged cone on every write can exhaust the
        // chip's path budget. Specialize only a complete, single choice
        // that actually selects an operand on the way to this register.
        if (alternatives == 1 && walk.selectedInput())
            projection.emplace(std::move(conditions));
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

void addOtherRead(FFNode& ff, BitRange bits) {
    bits = intersect(bits, {0, std::max(ff.bitSpan(), 1)});
    const std::pair read{int(bits.lo), int(bits.hi)};
    if (std::ranges::find(ff.other_reads, read) == ff.other_reads.end())
        ff.other_reads.push_back(read);
}

// The routes between two flops, source first, that the statements before found.
using KnownRoutes = std::set<std::tuple<const FFNode*, const FFNode*, BitRoute>>;

void recordRoute(FFEdge& edge, KnownRoutes& known, BitRoute route, LogicPaths::Id path, LogicPaths::Id fork) {
    const bool fresh = known.emplace(edge.source, edge.dest, route).second;
    if (auto* paths = g_extended->paths)
        paths->record(edge, path, fork, route, fresh);
    if (fresh)
        edge.bit_routes.push_back(route);
}

// Keep non-positional dependencies spanning a full word as one rectangle.
BitRoute repeatColumns(BitRoute bits, int stride, int count) {
    if (bits.positional || bits.dst_hi - bits.dst_lo < stride) {
        bits.word_stride = stride;
        bits.word_aligned = std::exchange(bits.positional, false);
    }
    bits.dst_hi += stride * (count - 1);
    return bits;
}

BitRoute repeatInputs(BitRoute bits, const Origin& origin) {
    if (!origin.word_read)
        return bits;
    // One full-span writer can retain its own row coordinates even
    // when another port names just one row of the same variable.
    int depth = uniformReadDepth(origin.ff->variable);
    if (!depth)
        depth = origin.ff->storage_depth;
    if (depth <= 1)
        return bits;
    const int stride = (origin.ff->bitSpan() / depth) << origin.word_read.shift;
    const int rows = origin.word_read.power == WordRead::all ? depth : 1 << origin.word_read.power;
    if (bits.positional || bits.word_aligned || bits.src_hi - bits.src_lo < stride) {
        bits.source_stride = stride;
        bits.word_aligned |= std::exchange(bits.positional, false);
    }
    bits.broadcast = false;
    bits.src_hi += stride * (rows - 1);
    return bits;
}

// A mask loop can repeat the same address and write gate on every column.
// Join adjacent columns in word coordinates before projecting them to RAM.
struct WordControls {
    struct Column {
        LogicPaths::Id path, fork;
        int lo, hi;
    };
    using Key = std::tuple<size_t, int, int, int>; // edge, source interval, word width
    std::map<Key, std::vector<Column>> groups;

    void emit(std::vector<FFEdge>& edges, KnownRoutes& known) {
        for (auto& [key, columns] : groups) {
            const auto [index, first, last, stride] = key;
            auto& edge = edges[index];
            const int width = edge.dest->bitSpan();
            std::ranges::sort(columns, {}, [](const Column& c) { return std::tie(c.path, c.fork, c.lo, c.hi); });
            size_t n = 0;
            bool whole = false;
            for (const auto& c : columns) {
                if (n && columns[n - 1].path == c.path && columns[n - 1].fork == c.fork && columns[n - 1].hi >= c.lo)
                    columns[n - 1].hi = std::max(columns[n - 1].hi, c.hi);
                else
                    columns[n++] = c;
                whole |= columns[n - 1].lo == 0 && columns[n - 1].hi == stride;
            }
            columns.resize(n);
            for (const auto& c : columns) {
                // A full-word witness covers every row. Keep the exact
                // first-row example of any narrower path through the data.
                const int hi = c.lo == 0 && c.hi == stride ? width : c.hi;
                if (!whole && width / stride > kMaxIndexedRows) {
                    const BitRoute bits{first, last, c.lo, c.hi, true, false};
                    recordRoute(edge, known, repeatColumns(bits, stride, width / stride), c.path, c.fork);
                    continue;
                }
                for (int base = 0; base < (whole ? stride : width); base += stride)
                    recordRoute(edge, known, {first, last, base + c.lo, base + hi, true, false}, c.path, c.fork);
            }
        }
    }
};

// On retry, treat adjacent copies of the same scalar like {N{bit}}.
// Group before tracing so all branches inherit the same destination span.
// Distinct aliases, uncertainties and the order of all other reads survive.
void routeOutputCopies(const slang::ast::Expression& expr, BitRange want, BitRange slice, const ReadSink& push) {
    std::optional<SignalBits> last;
    BitRange span;
    auto flush = [&] {
        if (!last)
            return;
        const bool single = span.hi == span.lo + 1;
        push(std::move(*last), {.output = span, .positional = single, .broadcast = !single});
        last.reset();
    };
    routeReads(expr, want, {slice, true}, [&](SignalBits read, Projection via) {
        const auto out = via.output;
        if (via != Projection{out, true} || out.hi != out.lo + 1 || read.uncertainSelection() ||
            read.bits.hi != read.bits.lo + 1) {
            flush();
            push(std::move(read), via);
            return;
        }
        if (last && *last == read && span.lo == out.hi) {
            span.lo = out.lo;
            return;
        }
        flush();
        last = std::move(read);
        span = out;
    });
    flush();
}

// Commit refinements together after the original routes have survived
// tracing. An overfull aggregate keeps every previous source and path.
void refineRows(Feed& feed) {
    const auto& refined = g_extended->refined_rows;
    if (refined.empty() || feed.incomplete)
        return;
    auto& origins = feed.origins;
    size_t total = origins.size();
    auto rows = [&](const Origin& o) { return refined.find({o.ff, o.source.lo, o.word_read}); };
    bool any = false;
    for (const auto& origin : origins) {
        if (!origin.refine || origin.inactive)
            continue;
        const auto it = rows(origin);
        if (it == refined.end())
            return;
        any = true;
        total += it->second.size() - 1;
        if (total > TraceGap::maxOrigins)
            return;
    }
    if (!any)
        return;
    const auto count = origins.size();
    origins.reserve(total);
    origins.resize(total);
    for (size_t i = count; i; --i) {
        auto origin = origins[i - 1];
        if (origin.refine && !origin.inactive) {
            for (auto [lo, word] : std::views::reverse(rows(origin)->second)) {
                origin.source = {lo, lo + 1};
                origin.word_read = word;
                origins[--total] = origin;
            }
        } else
            origins[--total] = origin;
    }
    assert(total == 0);
}

bool traceAssignment(const AssignInfo& assign, FFNode* dest, const std::unordered_map<FFNode*, size_t>& incoming,
                     std::vector<FFEdge>& edges, const std::unordered_map<std::string, FFNode*>& outputs,
                     const LocalValues& locals, KnownRoutes& known, HierarchyWalk& walk,
                     const std::vector<BitRange>& replaced, WordControls* columns,
                     std::optional<BitRange> window = {}) {
    const int depth = dest->parts.empty() && replaced.empty() && (!assign.in_loop || columns) && assign.assignment &&
                              assign.assignment->isNonBlocking()
                          ? dest->storage_depth
                          : 0;
    auto target = signalBits(*assign.target, false, nullptr, depth);
    if (depth && target && target->row_limit)
        g_extended->incomplete[dest->hier_path].merge({TraceGap::storageRows, assign.target->sourceRange.start()});
    const auto width = std::max(dest->bitSpan(), 1);
    const auto written = target ? shifted(target->bits, -startOf(*dest, target->bits.lo)) : BitRange{};
    const bool fixed = target && target->exact && !target->stride && written.hi <= width;
    // A variable address changes which word is written, not the bit
    // order within that word. Resolve the RHS once in first-word space.
    const bool byRow = target && target->exact && target->stride && assign.assignment && (!assign.in_loop || columns) &&
                       written.lo >= 0 && packRows(*target, *dest) &&
                       written.hi + target->rowOffset(target->count - 1) <= width;
    const bool repeated = byRow && target->count > kMaxIndexedRows;
    const auto slice = fixed || byRow ? window.value_or(written) : BitRange{0, width};
    Feed feed;
    // By an index that comes from a register or a port, or by the counter of a loop that writes the
    // same bits in each pass. `y[i] <= s[i]` picks nothing.
    bool picked = false;
    const slang::ast::Expression* condition = nullptr;
    auto resolve = [&](const SignalBits& signal, Projection via) {
        if (walk.isRetry() && feed.incomplete)
            return;
        const auto from = walk.trace(*g_instance_frame, signal, via);
        if (walk.isRetry() && from.incomplete) {
            feed.incomplete.merge(from.incomplete);
            return;
        }

        picked |= via.control && via.operation == "index" &&
                  ((fixed && assign.in_loop) ||
                   std::ranges::any_of(from.routes(), [](const Origin& o) { return o.port || !o.ff->temporary; }));
        if (dest->scalar_load && assign.value && locals.empty())
            feed.scalar = compose(scalarPath(*assign.value), from.scalar);
        auto* paths = g_extended->paths;
        LogicPaths::Id hop = 0;
        const auto* site = condition ? condition : assign.target;
        if (paths && !via.inactive && !from.routes().empty()) {
            const auto op =
                condition && !via.write_guard ? "if" : displayOperation(condition ? *condition : *assign.value, via);
            // A fixed bit and an indexed read can share this assignment and the same FF pair.
            const bool possible = signal.uncertainSelection() || (target && target->uncertainSelection());
            hop = recordStep(*paths, dest->hier_path, op, site->sourceRange.start(), via, possible);
            if (const auto& read = dest->blocking_read; read && !condition)
                hop = paths->join(paths->step(read->signal, "blocking", read->write, via.control, possible), hop);
        }
        project(feed, from, signal.bits, via, false, paths, hop, site->sourceRange.start(), walk.isRetry());
        // With more names than this one, a part of its trace that is missing can be data of the same bits.
        if (from.incomplete && dest->fanin_signals.size() > 1 && !via.control && !via.inactive)
            feed.undriven.push_back(via.output);
    };
    auto push = [&](const SignalBits& signal, Projection via) {
        if (const auto local = locals.find(signal.signal()); local != locals.end()) {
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
    } else {
        const auto taken = fixed || byRow ? storedBits(assign, written) : std::nullopt;
        const bool whole = !window;
        const auto want = whole ? taken.value_or(BitRange{}) : shifted(slice, -written.lo);
        if (walk.isRetry() && fixed && taken && locals.empty() &&
            assign.value->unwrapImplicitConversions().kind == slang::ast::ExpressionKind::Concatenation)
            routeOutputCopies(*assign.value, want, slice, push);
        else
            routeReads(*assign.value, want, {slice, taken.has_value()}, push);
        // Give each group of independent destination bits the same budget
        // as literal slice writes. Retain complete slices when another
        // bit still needs sampling. The same memo and walk budget apply.
        if (!walk.isRetry() && fixed && whole && taken && feed.incomplete.issues == TraceGap::origins &&
            assign.guards.empty() && locals.empty() && written.hi - written.lo > 1 &&
            written.hi - written.lo <= (1 << HierarchyWalk::maxSplitDepth) && taken->lo == 0 &&
            taken->hi == widthOf(*assign.value) && isWholeSignal(*assign.value)) {
            if (const auto read = signalBits(*assign.value);
                read && read->bits == *taken && !read->uncertainSelection()) {
                std::vector<BitRange> parts;
                bool resolved = false, stopped = false;
                walk.traceOutput(*g_instance_frame, *read, [&](const SignalBits& part, const Feed& from) {
                    resolved |= !from.incomplete;
                    stopped |= from.mayOmitSources();
                    parts.push_back(shifted(part.bits, written.lo));
                });
                if (resolved && !stopped && parts.size() > 1) {
                    for (const auto part : parts)
                        traceAssignment(assign, dest, incoming, edges, outputs, locals, known, walk, replaced, columns,
                                        part);
                    return true;
                }
            }
        }
        if (whole && taken && taken->hi - taken->lo < widthOf(*assign.value)) {
            // What only the other targets of the statement take is no input of this one.
            std::vector<SignalBits> reads;
            collectReads(*assign.value, reads);
            for (auto& read : reads)
                push(std::move(read), {slice, false, false, {}, true});
        }
    }
    if (!walk.isRetry() && feed.scalar != ScalarPath::Unknown && !feed.incomplete && !feed.ambiguous_driver && fixed &&
        feed.origins.size() == 1 && assign.guards.empty()) {
        const auto* owner = target->symbol ? &g_instance_frame->inst : ownerOf(*target->external);
        const auto it = incoming.find(feed.origins.front().ff);
        if (it != incoming.end() && owner &&
            onlyFlop(factsOf(*g_instance_facts, *owner), *target->signal(), dest, outputs))
            edges[it->second].scalar_path = feed.scalar;
    }
    // Inspect the sampled expression before adding the assignment guards.
    // A local FF and an unconstrained input can share one RHS wire.
    if (!walk.isRetry())
        dest->samples_input |= feed.incomplete || std::ranges::any_of(feed.origins, [](const Origin& origin) {
                                   return origin.port && !origin.inactive;
                               });
    // An input can also select the value, as in `s <= en ? 2'b01 : 2'b10`.
    for (const auto& origin : feed.origins)
        if (origin.port && !origin.inactive && !origin.guard)
            feed.undriven.push_back(origin.output);
    if (!walk.isRetry() && g_extended->summary && width == 1 &&
        (dest->nonblocking_copy || dest->unconditional_logic_load) && !feed.incomplete && feed.origins.size() == 2 &&
        feed.origins[0].port != feed.origins[1].port && std::ranges::all_of(feed.origins, [dest](const Origin& o) {
            return (o.port || (o.ff && o.ff != dest)) && !o.control && !o.inactive && o.positional &&
                   o.source.hi == o.source.lo + 1 && (o.operation == "^" || o.operation == "&" || o.operation == "|");
        })) {
        for (const auto& o : feed.origins)
            if (o.port)
                dest->input_logic_sources.push_back(
                    portSlice(g_extended->ports.at(o.port), o.port->getType(), o.source));
    }
    if (!walk.isRetry() && g_extended->summary && !byRow && dest->nonblocking_copy && !dest->storage_depth &&
        assign.value && !feed.incomplete && !feed.logic && feed.origins.size() == 1) {
        const auto& origin = feed.origins.front();
        const bool copy = isWholeSignal(*assign.value);
        const bool select = assign.value->unwrapImplicitConversions().kind == slang::ast::ExpressionKind::ElementSelect;
        const bool plain = !origin.inactive && !origin.control && !origin.repeated && origin.positional &&
                           origin.operation.empty() && origin.output.lo == 0 && origin.output.hi == width;
        if (plain && origin.ff && copy && origin.source.lo == 0 && origin.source.hi == width &&
            origin.ff->width == width)
            dest->copied_from = origin.ff;
        if (plain && origin.port && (copy || (width == 1 && select))) {
            const auto& port = g_extended->ports.at(origin.port);
            const auto& type = origin.port->getType();
            const bool whole = port.width == width && origin.source.lo == 0 && origin.source.hi == width;
            const bool singleBit = width == 1 && select && origin.source.hi == origin.source.lo + 1;
            if ((whole && width == 1) || ((whole || singleBit) && type.isIntegral() && type.hasFixedRange() &&
                                          type.getFixedRange().width() == port.width)) {
                dest->input_port = portSlice(port, type, origin.source);
            }
        }
    }
    // The value and the word select are independent projections. Keep
    // their bounded samples separate until both have been traced.
    std::vector<Origin> word;
    if (byRow) {
        feed.unpack();
        word.swap(feed.origins);
        feed.compacted = 0;
    }
    bool indexed = false;
    if (target && (!target->exact || target->stride)) {
        std::vector<SignalBits> indices;
        collectIndexReads(*assign.target, indices);
        // A bounded loop can still be an unconditional bit-for-bit copy.
        indexed = !dest->plain_capture && !indices.empty();
        const bool read = std::exchange(picked, false);
        for (const auto& index : indices)
            push(index, {slice, false, true, "index"});
        dest->addressed |= picked;
        picked |= read;
    }
    const bool indexed_read = picked; // an index in a condition picks no value
    for (const auto* guard : assign.guards) {
        if (dest->reset && dest->reset->is_async) {
            std::vector<SignalBits> reads;
            collectReads(*guard, reads);
            if (reads.size() == 1 && reads[0].signal()->getHierarchicalPath() == dest->reset->declared_path)
                continue;
        }
        condition = guard;
        const auto* selected = walk.conditions() ? walk.conditions()->simplify(*g_instance_frame, *guard) : nullptr;
        routeWriteReads(*guard, selected, {}, {slice, false, true, "if"}, push);
    }
    if (walk.isRetry() && feed.incomplete)
        return false;
    // Keep the usual samples if even one route is missing on retry.
    // A separate memo protects complete routes at other destinations.
    if (!walk.isRetry() && feed.incomplete.issues == TraceGap::origins) {
        HierarchyWalk retry(outputs, g_extended->selector_retry, *g_instance_facts);
        if (traceAssignment(assign, dest, incoming, edges, outputs, locals, known, retry, replaced, columns, window))
            return true;
    }
    if (feed.incomplete)
        g_extended->incomplete[dest->hier_path].merge(feed.incomplete);
    if (feed.mayOmitSources())
        g_extended->missing_sources.insert(dest);
    feed.unpack();
    if (!word.empty()) {
        word.insert(word.end(), feed.origins.begin(), feed.origins.end());
        word.swap(feed.origins);
        feed.compacted = 0;
    }
    coalesce(feed, g_extended->paths, false);
    if (!walk.isRetry())
        refineRows(feed);
    auto eachWrite = [&](BitRange bits, bool aligned, auto&& live) {
        auto emit = [&](BitRange row) {
            if (replaced.empty()) {
                live(row, int64_t{0});
                return;
            }
            for (auto part : without(row, replaced))
                live(part, part.lo - row.lo);
        };
        if (!byRow || bits.empty()) {
            emit(bits);
            return;
        }
        // An enable or address covers contiguous words in one interval.
        // Aligned lanes and fields separated by spare pins need distinct rows.
        if (repeated || (!aligned && target->offsets.empty() && bits.hi - bits.lo == target->stride)) {
            emit(BitRange{bits.lo, bits.hi + target->rowOffset(target->count - 1)});
            return;
        }
        for (int64_t i = 0; i < target->count; ++i)
            emit(shifted(bits, target->rowOffset(i)));
    };
    for (const auto& range : feed.undriven)
        if (const auto bits = intersect(range, slice); !bits.empty())
            eachWrite(bits, false,
                      [&](BitRange dst, int64_t) { dest->outside_data.emplace_back(int(dst.lo), int(dst.hi)); });
    for (const auto& origin : feed.origins) {
        if (origin.inactive) {
            if (const auto it = incoming.find(origin.ff); it != incoming.end())
                g_extended->masked.insert(it->second);
            continue;
        }
        auto dst = intersect(origin.output, slice);
        if (origin.port) {
            if (g_extended->summary) {
                auto& uses = g_extended->ports.at(origin.port).uses;
                if (replaced.empty())
                    uses.push_back({origin.source, dest});
                else
                    eachWrite(dst, origin.positional, [&](BitRange out, int64_t offset) {
                        auto bits = origin.source;
                        if (origin.positional) {
                            bits.lo += offset;
                            bits.hi = bits.lo + out.hi - out.lo;
                        }
                        uses.push_back({bits, dest});
                    });
            }
            continue;
        }
        auto src = intersect(origin.source, {0, std::max(1, origin.ff->bitSpan())});
        auto routes = [&](auto&& record) {
            const bool aligned = origin.positional && src.hi - src.lo == dst.hi - dst.lo;
            if (repeated && !dst.empty()) {
                const BitRoute bits{int(src.lo),    int(src.hi), int(dst.lo),     int(dst.hi),
                                    origin.control, aligned,     origin.broadcast};
                record(repeatInputs(repeatColumns(bits, int(target->stride), int(target->count)), origin));
                return true;
            }
            bool emitted = false;
            eachWrite(dst, aligned, [&](BitRange out, int64_t offset) {
                const auto lo = src.lo + (aligned ? offset : 0);
                const auto hi = aligned ? lo + out.hi - out.lo : src.hi;
                record(repeatInputs(
                    {int(lo), int(hi), int(out.lo), int(out.hi), origin.control, aligned, origin.broadcast}, origin));
                emitted = true;
            });
            return emitted;
        };
        if (origin.ff == dest) {
            if (origin.control)
                addOtherRead(*dest, origin.source);
            routes([&](BitRoute route) {
                route.positional &= !origin.logic; // a mux only holds the value
                if (known.emplace(dest, dest, route).second)
                    (origin.control ? dest->own_controls : dest->own_routes).push_back(route);
            });
            continue;
        }
        const auto it = incoming.find(origin.ff);
        if (it == incoming.end())
            continue;
        auto& edge = edges[it->second];
        edge.display_partial |= origin.loss != Origin::Loss::None;
        edge.indexed_write |= indexed;
        edge.indexed_read |= indexed_read && !origin.control;
        edge.mux_select |= origin.control && (origin.operation == "?:" || origin.operation == "if");
        edge.reconvergent |= origin.repeated;
        if (!origin.operation.empty())
            edge.operation = origin.operation;
        if (src.empty() || dst.empty()) {
            // A dynamic memory write can represent multiple rows in one
            // FF node. A live read outside its recorded width still counts.
            edge.display_partial = true;
            g_extended->unmapped.insert(it->second);
            continue;
        }
        if (columns && byRow && origin.control && !origin.word_read && !origin.positional && !origin.broadcast &&
            replaced.empty() && target->offsets.empty() && dst.lo >= 0 && dst.hi <= target->stride &&
            target->count * target->stride == width) {
            auto& group = columns->groups[{it->second, int(src.lo), int(src.hi), int(target->stride)}];
            const auto other = g_extended->paths ? g_extended->paths->wholeAlternate(origin.path, origin.fork) : 0;
            group.push_back({origin.path, other ? 0 : origin.fork, int(dst.lo), int(dst.hi)});
            if (other)
                group.push_back({other, 0, int(dst.lo), int(dst.hi)});
            continue;
        }
        const bool live = routes([&](BitRoute route) { recordRoute(edge, known, route, origin.path, origin.fork); });
        if (!live)
            g_extended->masked.insert(it->second);
    }
    return true;
}

void registerPorts(const slang::ast::InstanceSymbol& inst) {
    using namespace slang::ast;
    for (const auto* sym : inst.body.getPortList()) {
        if (!sym || sym->kind != SymbolKind::Port)
            continue;
        const auto& port = sym->as<PortSymbol>();
        if (!port.internalSymbol || !ValueSymbol::isKind(port.internalSymbol->kind) ||
            port.direction == ArgumentDirection::Ref)
            continue;
        const auto& value = port.internalSymbol->as<ValueSymbol>();
        g_extended->ports.emplace(&value, Boundary{std::string(inst.name) + "." + std::string(port.name),
                                                   port.direction == ArgumentDirection::In, widthOf(&value.getType()),
                                                   port.direction == ArgumentDirection::InOut});
    }
}

void reportPorts(const slang::ast::InstanceSymbol& inst, const std::unordered_map<std::string, FFNode*>& outputs,
                 std::vector<CrossingReport>& results, std::vector<OutputRoute>& routes,
                 const std::vector<FFEdge>& edges) {
    using namespace slang::ast;
    const InstanceFrame frame{inst, std::string(inst.name)};
    // Each output has a limit of its own, so that a wide one does not hide what the next one shows.
    auto newWalk = [&] { return HierarchyWalk(outputs, g_extended->memo, *g_instance_facts); };
    std::unordered_set<std::string> visited; // by the outputs whose trace is not complete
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
    // What each output shows. It can name parts of signals or several of them, as `.y({t, q})` does.
    for (const auto* symbol : inst.body.getPortList()) {
        std::vector<const PortSymbol*> parts;
        if (const auto* port = symbol ? symbol->as_if<PortSymbol>() : nullptr)
            parts = {port};
        else if (const auto* several = symbol ? symbol->as_if<MultiPortSymbol>() : nullptr)
            parts.assign(several->ports.rbegin(), several->ports.rend()); // from the low bits up
        auto show = [&](const SignalBits& read, const Projection& via) {
            auto walk = newWalk();
            walk.traceOutput(frame, read, [&](const SignalBits& part, const Feed& from) {
                const auto name = std::string(inst.name) + "." + std::string(symbol->name);
                for (const auto& origin : from.routes()) {
                    const auto output = shifted(origin.output, via.output.lo - read.bits.lo);
                    if (!origin.ff || origin.inactive || output.hi > std::numeric_limits<int>::max())
                        continue;
                    if (const auto src = intersect(origin.source, {0, std::max(1, origin.ff->bitSpan())}); !src.empty())
                        routes.push_back({origin.ff, name,
                                          repeatInputs({int(src.lo), int(src.hi), int(output.lo), int(output.hi),
                                                        origin.control, origin.positional},
                                                       origin),
                                          std::string(origin.operation)});
                }
                if (!from.incomplete)
                    return;
                // One output is enough to show a register bit that the trace leaves out.
                std::unordered_multimap<const FFNode*, BitRange> traced;
                for (const auto& origin : from.routes())
                    if (!origin.inactive)
                        traced.emplace(origin.ff, origin.source);
                walk.reach(frame, part, visited, [&](const Origin& origin) {
                    const auto src = intersect(origin.source, {0, std::max(1, origin.ff->bitSpan())});
                    const auto [first, last] = traced.equal_range(origin.ff);
                    if (!src.empty() && std::none_of(first, last, [&](const auto& found) {
                            return intersect(found.second, src) == src;
                        }))
                        routes.push_back({origin.ff, name, {int(src.lo), int(src.hi), 0, 0, false, false}, {}});
                });
            });
        };
        BitRange bits{0, 0};
        for (const auto* part : parts) {
            bits = {bits.hi, bits.hi + widthOf(&part->getType())};
            if (part->direction != ArgumentDirection::Out && part->direction != ArgumentDirection::InOut)
                continue;
            if (const auto* names = part->getInternalExpr())
                routeReads(*names, {}, {bits, true}, show);
            else if (part->internalSymbol && ValueSymbol::isKind(part->internalSymbol->kind))
                show({&part->internalSymbol->as<ValueSymbol>(), {}, shifted(bits, -bits.lo)}, {bits, true});
        }
    }
    for (auto& [symbol, port] : g_extended->ports) {
        std::vector<std::string> aliases;
        if (!port.input) {
            newWalk().traceOutput(frame, {symbol, {}, {0, port.width}}, [&](const SignalBits&, const Feed& from) {
                if (from.incomplete)
                    g_extended->incomplete[port.path].merge(from.incomplete);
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
                    if (origin.ff && !origin.inactive)
                        port.uses.push_back({origin.output, origin.ff});
            });
        }
        if (port.inout || (!g_extended->summary && !g_extended->report_output_boundaries))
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
        ClockDomain* external = nullptr;
        if (clocks && g_extended->summary) {
            const auto it = clocks->sgdc_port_clocks.find(port.path);
            if (it != clocks->sgdc_port_clocks.end())
                external = it->second;
        }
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
            if (domains.empty())
                continue;
            // A tag-pair exception can make only two of three clocks
            // asynchronous. Comparing every clock to one reference misses it.
            const auto differs = [&](const auto* a) {
                return std::ranges::any_of(domains, [&](const auto* b) { return !clocks->sameCaptureDomain(*a, *b); });
            };
            const bool mixed = domains.size() > 1 && (!clocks || std::ranges::any_of(domains, differs));
            // Prefer an asynchronous driver when only some of the internal
            // clocks are asynchronous to the external clock.
            FFNode* mismatch = nullptr;
            if (!mixed && external && data) {
                for (const auto& [_, ff] : endpoints) {
                    if (clocks->sameCaptureDomain(*external, *ff->domain))
                        continue;
                    mismatch = ff;
                    if (clocks->isAsynchronous(external, ff->domain))
                        break;
                }
            }
            if (!mixed && !mismatch)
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
            if (!mixed)
                r.rationale = std::string(port.input ? "SGDC input launch clock " : "SGDC output capture clock ") +
                              external->canonical_name + " differs from the internal sampling domain. " +
                              (port.input ? "First captures: " : "Last drivers: ");
            else if (reset)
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
            auto* first = mismatch ? mismatch : endpoints.begin()->second;
            r.source_signal = port.input ? key : first->hier_path;
            r.dest_signal = port.input ? first->hier_path : key;
            r.source_domain = port.input ? external : first->domain;
            r.dest_domain = port.input ? first->domain : (mixed ? nullptr : external);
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

std::optional<std::pair<int64_t, int64_t>> writtenBits(const slang::ast::Expression& target) {
    if (const auto signal = signalBits(target)) // an index can pick each of the rows
        return std::pair(signal->bits.lo, signal->bits.hi + signal->rowOffset(signal->count - 1));
    // A modport port that is a concatenation has bits of its own.
    const auto& port = isSelect(target) ? selectedBase(target) : target;
    const auto bits = constantPart(target).value_or(BitRange{0, widthOf(port)});
    return modportValue(port) ? std::optional(std::pair(bits.lo, bits.hi)) : std::nullopt;
}

std::vector<std::pair<int64_t, int64_t>> writtenParts(const slang::ast::Expression& target) {
    std::vector<std::pair<int64_t, int64_t>> parts;
    if (auto signal = signalBits(target); signal && signal->exact && signal->stride) {
        signal->mergeWholeRows();
        for (int64_t i = 0; i < signal->count; ++i) {
            const auto bits = shifted(signal->bits, signal->rowOffset(i));
            parts.emplace_back(bits.lo, bits.hi);
        }
    } else if (const auto bits = writtenBits(target))
        parts.push_back(*bits);
    return parts;
}

std::vector<BitsRead> bitsRead(const slang::ast::Expression& expr) {
    std::vector<SignalBits> reads;
    collectReads(expr, reads);
    std::vector<BitsRead> result;
    for (const auto& read : reads)
        result.push_back({&canonicalSignal(*read.signal()), read.bits.lo, read.bits.hi});
    return result;
}

std::vector<NameRead> namesRead(const slang::ast::Expression& expr) {
    std::vector<SignalBits> reads;
    collectReads(expr, reads);
    std::vector<NameRead> result;
    for (const auto& read : reads)
        if (const auto* signal = read.signal()) {
            auto& name = result.emplace_back(read.name, &canonicalSignal(*signal), std::nullopt, hasOwnName(read));
            if (!read.uncertainSelection())
                name.bits.emplace(read.bits.lo, read.bits.hi);
        }
    return result;
}

// The flops that feed what the reads by `name` read. Two signals can have one name: that of a module and that of
// a block in it, or `s.a` and an escaped `\s.a `. Sets has_comb when a path goes through logic.
static std::vector<FFNode*> sourcesOf(const std::string& name, const std::vector<SignalBits>& reads,
                                      const std::unordered_map<std::string, FFNode*>& output_map, bool& has_comb) {
    std::vector<FFNode*> result;
    if (!g_instance_frame || !g_instance_facts || !g_walk_memo)
        return result;
    HierarchyWalk walk(output_map, *g_walk_memo, *g_instance_facts);
    std::vector<const slang::ast::ValueSymbol*> done;
    for (const auto& read : reads) {
        if (read.name != name || std::ranges::find(done, read.signal()) != done.end())
            continue;
        done.push_back(read.signal());
        std::vector<BitRange> ranges;
        for (const auto& other : reads)
            if (other.name == name && other.signal() == read.signal())
                ranges.push_back(other.bits);
        for (const auto& bits : merged(std::move(ranges))) {
            const auto feed = walk.trace(*g_instance_frame, SignalBits{read.symbol, read.external, bits});
            for (auto* ff : feed.flops)
                if (std::ranges::find(result, ff) == result.end())
                    result.push_back(ff);
            has_comb |= feed.logic;
        }
    }
    return result;
}

// A first reset stage must feed only its successor. Named asynchronous
// controls, clocks and primitive terminals can consume it without a data
// edge. Use the same bit walk as ordinary reads, including through logic.
static void markPinSources(const slang::ast::Expression& expr,
                           const std::unordered_map<std::string, FFNode*>& output_map, bool event = false) {
    std::vector<SignalBits> reads;
    collectReads(expr, reads);
    HierarchyWalk walk(output_map, *g_walk_memo, *g_instance_facts);
    for (const auto& read : reads)
        for (auto* ff : walk.trace(*g_instance_frame, read).flops)
            ff->drives_event_or_primitive = true;
    if (!event || !g_extended)
        return;
    HierarchyWalk bits(output_map, g_extended->memo, *g_instance_facts);
    for (const auto& read : reads) {
        const auto feed = bits.trace(*g_instance_frame, read);
        for (const auto& origin : feed.routes())
            if (origin.ff && !origin.inactive)
                addOtherRead(*origin.ff, origin.source);
    }
}

static void markPrimitiveSources(const slang::ast::PrimitiveInstanceSymbol& inst,
                                 const std::unordered_map<std::string, FFNode*>& output_map) {
    for (const auto* pin : inst.getPortConnections())
        if (pin)
            markPinSources(*pin, output_map);
}

// A later blocking write replaces the earlier D lanes but not a value
// already read from them. A queued NBA wins over every blocking write.
std::vector<BitRange> replacedColumns(const AssignInfo& write, const FFNode& ff, std::span<const AssignInfo> block,
                                      bool forwarded) {
    auto direct = [](const AssignInfo& w) {
        return w.assignment && !w.assignment->isLValueArg() && !w.assignment->isCompound() &&
               !w.assignment->timingControl && !w.in_loop;
    };
    if (!direct(write) || write.target != &write.assignment->left())
        return {};
    const bool queued = write.assignment->isNonBlocking();
    if (queued)
        block = block.subspan(&write - block.data() + 1);
    else if (!forwarded || ff.overlaps || !ff.parts.empty())
        return {};
    if (block.empty() || block.size() > kMaxIndexedRows)
        return {};
    const auto* symbol = writtenVariable(*write.target);
    // Only apply variable offsets to a whole packed register. Split
    // writers may number both D ranges starting at local bit zero.
    if (!symbol || symbol != ff.variable || !symbol->getType().isIntegral() ||
        widthOf(&symbol->getType()) != ff.bitSpan() || (!queued && !symbol->getType().isSimpleBitVector()))
        return {};
    std::vector<BitRange> columns;
    std::map<std::pair<int64_t, int64_t>, WrittenArms> covered;
    for (const auto& next : block) {
        if (!direct(next) || next.statement == write.statement || next.body_guards || next.skippable ||
            (!next.assignment->isNonBlocking() && (queued || &next < &write)) ||
            writtenVariable(*next.target) != symbol)
            continue;
        const auto fixed = signalBits(*next.target);
        if (!fixed || fixed->symbol != symbol || fixed->uncertainSelection())
            continue;
        const auto bits = fixed->bits;
        if (next.path.empty() ? next.guards.empty() : covered[{bits.lo, bits.hi}].add(next, {}))
            columns.push_back(bits);
    }
    return merged(std::move(columns));
}

// The module body and generate scopes use the same rules for indexed
// destinations and for controls shared with the data being written.
static void processBlockEdges(const slang::ast::ProceduralBlockSymbol& block, const slang::ast::Scope& scope,
                              DynamicWriters& dynamic, std::unordered_set<const slang::ast::ValueSymbol*>& tracedEvents,
                              const std::string& path, const std::unordered_map<std::string, FFNode*>& output_map,
                              std::vector<FFEdge>& edges) {
    const auto& body = block.getBody();
    std::vector<const slang::ast::Expression*> enables;
    if (const auto* timed = body.as_if<slang::ast::TimedStatement>()) {
        auto events = slang::ast::makeVisitor([&](auto&, const slang::ast::SignalEventControl& named) {
            const auto& event = clock_detail::clockEvent(named);
            if (event.edge != slang::ast::EdgeKind::None) {
                // Only a bare scalar names the same complete read across blocks.
                // Each iff expression still belongs to its own assignment guards.
                const auto* pin = event.expr.as_if<slang::ast::NamedValueExpression>();
                if (!pin || !pin->type->isScalar() || tracedEvents.insert(&pin->symbol).second)
                    markPinSources(event.expr, output_map, true);
                if (event.iffCondition) {
                    markPinSources(*event.iffCondition, output_map);
                    enables.push_back(event.iffCondition);
                }
            }
        });
        timed->timing.visit(events);
    }
    std::vector<AssignInfo> assignments;
    collectAssignments(body, assignments);
    for (auto& assign : assignments)
        assign.guards.insert(assign.guards.end(), enables.begin(), enables.end());
    StoredValues stored(assignments);
    const SliceWriters writers(scope, assignments);
    std::unordered_map<FFNode*, std::unordered_map<FFNode*, size_t>> incoming;
    KnownRoutes known;
    auto connect = [&](const AssignInfo& assign, FFNode* dest, const LocalValues& localValues, WordControls* columns,
                       const std::vector<BitRange>& replaced) {
        if (!replaced.empty()) {
            if (const auto place = signalBits(*assign.target); place && place->symbol == dest->variable) {
                const auto end = place->bits.hi + place->rowOffset(place->count - 1);
                if (std::ranges::any_of(replaced, [&](auto r) { return r.lo <= place->bits.lo && r.hi >= end; }))
                    return;
            }
        }
        auto value = connectionReads(assign, localValues);
        const auto dataCount = value.data.size();
        // The body of `bus.get()` names the signals of its own scope without their path.
        for (const auto& read : value.reads) {
            const auto* signal = read.signal();
            if (!signal || !dest->variable || signal->getParentScope() == dest->variable->getParentScope() ||
                std::ranges::find(value.data, read.name) == value.data.end())
                continue;
            const auto full = signal->getHierarchicalPath();
            if (hasOwnName(read))
                dest->stored_inputs.push_back(full + read.name.substr(signal->name.size()));
            else if (read.name.starts_with(full)) // separateNames() gave it the path
                dest->stored_inputs.push_back(read.name);
        }
        if (!localValues.empty()) {
            dest->stored_inputs.insert(dest->stored_inputs.end(), value.data.begin(), value.data.end());
            if (dest->targets.size() == 1 && !dest->overlaps && assign.value && !assign.in_loop && assign.assignment &&
                assign.assignment->isNonBlocking() && !assign.assignment->timingControl &&
                !assign.assignment->isCompound() && assign.guards.empty() && !assign.skippable &&
                namedSignal(*assign.target) == dest->variable) {
                const auto& rhs = assign.value->unwrapImplicitConversions();
                const auto* symbol = namedSignal(rhs);
                const auto it = localValues.find(symbol);
                if (symbol && symbol != dest->variable && it != localValues.end() && it->second.blocking_source &&
                    widthOf(rhs) == dest->width) {
                    const auto* target = it->second.blocking_source->target;
                    dest->blocking_read = std::make_shared<BlockingRead>(
                        symbol->getHierarchicalPath(), target->sourceRange.start(), rhs.sourceRange.start());
                }
            }
        }
        appendReadNames(value.reads, value.data);
        std::unordered_set<FFNode*> excluded;
        std::optional<WriteConditions> projection;
        if (g_extended && g_instance_frame && localValues.empty() && !assign.required.empty() && assign.value) {
            const auto target = signalBits(*assign.target);
            if (target && (!target->exact || target->stride))
                excluded = excludedWriteSources(assign, value.reads, output_map, projection);
        }
        auto& sources = incoming[dest];
        const auto firstEdge = edges.size();
        for (size_t i = 0; i < value.data.size(); ++i) {
            const auto& name = value.data[i];
            const bool control = i >= dataCount;
            // Asynchronous reset pins have their own provenance checks.
            if (control && dest->reset && dest->reset->is_async) {
                bool resets = dest->reset->hier_path == path + "." + name || dest->reset->hier_path == name ||
                              dest->reset->declared_path == name;
                // In the body of `bus.get()`, the name of the reset can be that of another signal.
                const auto read = std::ranges::find(value.reads, name, &SignalBits::name);
                const auto* signal = read == value.reads.end() ? nullptr : read->signal();
                if (resets && signal && signal->name == name) {
                    const auto full = signal->getHierarchicalPath();
                    resets = full == dest->reset->hier_path || full == dest->reset->declared_path;
                }
                if (resets)
                    continue;
            }
            // Also in a stream, whose data is not among the first names.
            bool logic = std::ranges::find(value.logic, name) != value.logic.end();
            for (auto* source : sourcesOf(name, value.reads, output_map, logic)) {
                if (!source || source == dest || excluded.contains(source))
                    continue;
                auto [it, inserted] = sources.emplace(source, edges.size());
                if (!inserted) {
                    auto& prior = edges[it->second];
                    prior.has_comb_logic |= logic;
                    prior.control_only &= control;
                    if (it->second >= firstEdge)
                        prior.comb_path.push_back(name);
                    continue;
                }
                FFEdge edge;
                edge.source = source;
                edge.dest = dest;
                edge.comb_path = {name};
                edge.has_comb_logic = logic;
                edge.control_only = control;
                edges.push_back(std::move(edge));
            }
        }
        if (g_extended && g_instance_frame) {
            // A write-specific projection must never replace the same
            // signal's unguarded dependencies at a different receiver.
            WalkMemo local;
            HierarchyWalk walk(output_map, projection ? local : g_extended->memo, *g_instance_facts,
                               projection ? &*projection : nullptr);
            traceAssignment(assign, dest, sources, edges, output_map, localValues, known, walk, replaced, columns);
        }
    };
    // Whether a flop of another domain, and not the receiver itself, supplies the value.
    auto takesCrossing = [&](const AssignInfo& assign, const FFNode& dest) {
        if (std::ranges::all_of(assign.path, [](const BlockStep& step) { return step.arm; }))
            return false; // no loop
        const auto value = connectionReads(assign, {});
        bool crosses = false, logic = false;
        for (const auto& name : value.data)
            for (const auto* source : sourcesOf(name, value.reads, output_map, logic)) {
                if (source == &dest)
                    return false;
                crosses |= source && source->domain && dest.domain &&
                           (g_extended && g_extended->clocks
                                ? !g_extended->clocks->sameCaptureDomain(*source->domain, *dest.domain)
                                : source->domain->canonical_name != dest.domain->canonical_name);
            }
        return crosses;
    };
    struct Superseded {
        const AssignInfo* write;
        FFNode* dest;
        LocalValues inputs;
    };
    std::vector<Superseded> hidden;
    for (auto& assign : assignments) {
        if (assign.target)
            assign.lhs_name += writers.suffix(assign.lhs_name, *assign.target, dynamic);
        auto* dest = flopAt(output_map, registerPath(path, assign.lhs_name, *assign.target),
                            writtenVariable(*assign.target), &block);
        if (!dest && stored.full())
            continue;
        auto localValues = stored.readBy(assign);
        stored.add(assign, localValues);
        if (!dest)
            continue;
        // Later reads still see the blocking value through stored.add().
        // Only its own final D input is superseded.
        if (!stored.full() && stored.overwritten(assign, *dest)) {
            hidden.push_back({&assign, dest, std::move(localValues)});
            continue;
        }
        LoopPasses passes;
        if (assign.value && assign.assignment && assign.assignment->isNonBlocking() && localValues.empty() &&
            assign.target->type->isIntegral()) {
            TraceGap gap;
            passes = loopBindings(
                assign, *assign.value, dest->storage_depth ? LoopTarget::Storage : LoopTarget::Capture, &gap,
                dest->parts.empty() ? dest->storage_depth : 0, !dest->storage_depth && takesCrossing(assign, *dest));
            if (gap && g_extended)
                g_extended->incomplete[dest->hier_path].merge(gap);
        }
        const auto replaced = replacedColumns(assign, *dest, assignments, !stored.full());
        if (passes.empty()) {
            connect(assign, dest, localValues, nullptr, replaced);
            if (!replaced.empty() && !assign.assignment->isNonBlocking())
                hidden.push_back({&assign, dest, std::move(localValues)});
            continue;
        }
        // Storage and the FF identity belong to the assignment. Its data
        // and guards belong to individual writes to that same register.
        WordControls columns;
        for (const auto& pass : passes) {
            const FixedIndices fixed(pass);
            connect(assign, dest, localValues, &columns, replaced);
        }
        columns.emit(edges, known);
    }
    // If local forwarding ran out of work, keep the conservative inputs.
    if (stored.full())
        for (const auto& prior : hidden)
            connect(*prior.write, prior.dest, prior.inputs, nullptr, {});
}

static void processInstanceEdges(const slang::ast::InstanceSymbol& inst, const std::string& inst_path,
                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                 std::vector<FFEdge>& edges);

static void processScopeForEdges(const slang::ast::Scope& scope, const std::string& path,
                                 const std::unordered_map<std::string, FFNode*>& output_map,
                                 std::vector<FFEdge>& edges) {
    using namespace slang::ast;
    DynamicWriters dynamic(scope);
    std::unordered_set<const ValueSymbol*> tracedEvents;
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
                processBlockEdges(block, scope, dynamic, tracedEvents, path, output_map, edges);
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

// Resolve writer masks only after cross-instance drivers have been merged.
// Before then a wire may appear single-driven or have no known driver.
static void collectStorage(ExtendedWalk& context, const auto& nodes) {
    // A fixed writer can split off a row. Disallow folding for the entire
    // variable then, even if another write covers the full array.
    for (const auto& ff : nodes) {
        if (!ff->variable)
            continue;
        const auto& type = ff->variable->getType();
        if (!type.isUnpackedArray() || !type.hasFixedRange() || !type.getArrayElementType()->isIntegral())
            continue;
        const auto depth = type.getFixedRange().fullWidth();
        if (depth <= 1)
            continue;
        std::vector<MemoryAccess> writes;
        const auto stride = widthOf(type.getArrayElementType());
        for (const auto* target : ff->targets) {
            const auto write = memoryAccess(*target, *ff->variable, true);
            if (!write || (!write->rows.fixed && write->columns == BitRange{0, stride})) {
                // A whole-array reset or a fully unconstrained writer can reach every cell.
                writes.clear();
                break;
            }
            writes.push_back(*write);
        }
        if (stride > 0 && !writes.empty())
            context.writes.emplace(ff.get(), std::move(writes));
        auto [it, _] = context.storage_depths.try_emplace(&canonicalSignal(*ff->variable), int(depth));
        if (!ff->parts.empty() || ff->bitSpan() <= 0 || uint64_t(ff->bitSpan()) != type.getSelectableWidth())
            it->second = 0;
    }
}

void ConnectivityBuilder::findFFtoFFEdges(const std::unordered_map<std::string, FFNode*>& output_map,
                                          std::vector<CrossingReport>* boundaries, std::vector<OutputRoute>* outputs) {
    // Instance facts and resolutions, shared by the whole walk.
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
        addWrittenDrivers(inventory, instance_facts);
        collectStorage(*g_extended, ff_nodes_);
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

// A control dependency covers every Q/D pair in its rectangle. If the
// retained rectangles cover the entire pair of FFs, dropped control
// occurrences cannot add a pin. A data occurrence could add another role.
static bool completeControlMap(const FFEdge& edge) {
    const int width = edge.source->bitSpan(), height = edge.dest->bitSpan();
    if (width <= 0 || height <= 0 || edge.bit_routes.empty())
        return false;
    bool whole = false;
    for (const auto& r : edge.bit_routes) {
        if (!r.control || r.positional || r.broadcast || r.word_stride || r.source_stride || r.src_lo < 0 ||
            r.src_hi > width || r.src_lo >= r.src_hi || r.dst_lo < 0 || r.dst_hi > height || r.dst_lo >= r.dst_hi)
            return false;
        whole |= r.src_lo == 0 && r.src_hi == width && r.dst_lo == 0 && r.dst_hi == height;
    }
    if (whole)
        return true;

    std::vector<const BitRoute*> ordered;
    ordered.reserve(edge.bit_routes.size());
    for (const auto& r : edge.bit_routes)
        ordered.push_back(&r);
    std::ranges::sort(ordered, {}, &BitRoute::dst_lo);
    // For this source bit, join adjacent D intervals. The same coverage
    // holds up to the nearest end of a rectangle used in the proof.
    size_t budget = TraceGap::maxOrigins * 8;
    for (int x = 0; x < width;) {
        int y = 0, next = width;
        for (const auto* r : ordered) {
            if (!budget-- || r->dst_lo > y)
                return false;
            if (r->src_lo <= x && x < r->src_hi && y < r->dst_hi) {
                next = std::min(next, r->src_hi);
                y = r->dst_hi;
                if (y == height)
                    break;
            }
        }
        if (y < height)
            return false;
        x = next;
    }
    return true;
}

void ConnectivityBuilder::analyzeWithRoutes(std::vector<OutputRoute>& outputs, std::vector<CrossingReport>* boundaries,
                                            std::vector<PortSummary>* ports, const ClockDatabase* clocks,
                                            LogicPaths* paths) {
    ExtendedWalk context{ports, clocks, boundaries != nullptr, paths};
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
    // A live use on any assignment wins. A mask can exclude an FF even
    // when its siblings have more lane mappings than the trace can show.
    for (const auto index : context.masked) {
        auto& edge = edges_[index];
        if (edge.bit_routes.empty() && !context.unmapped.contains(index) &&
            !context.missing_sources.contains(edge.dest))
            edge.source = nullptr;
    }
    // Unmapped indices still refer to the original edge order.
    for (size_t index = 0; index < edges_.size(); ++index) {
        auto& edge = edges_[index];
        if (!edge.source)
            continue;
        edge.bit_mapping_missing = edge.bit_routes.empty();
        const auto gap = context.incomplete.find(edge.dest->hier_path);
        edge.bit_mapping_partial = gap != context.incomplete.end();
        // Rules need the complete receiver cone. A displayed FF pair can
        // have all its lanes even if another source was sampled.
        edge.display_partial = edge.bit_mapping_partial &&
                               (!edge.display_path || gap->second.issues != TraceGap::origins ||
                                context.missing_sources.contains(edge.dest) || context.unmapped.contains(index) ||
                                (edge.display_partial && !completeControlMap(edge)));
    }
    std::erase_if(edges_, [](const FFEdge& edge) { return !edge.source; });
    if (paths)
        paths->incomplete = context.incomplete;
    if (!ports || !boundaries)
        return;
    std::sort(ports->begin(), ports->end(), [](const auto& left, const auto& right) { return left.port < right.port; });
    std::map<uint8_t, std::vector<std::string>> groups;
    for (const auto& [name, gap] : context.incomplete)
        groups[gap.issues].push_back(name);
    size_t ordinal = 0;
    for (auto& [issues, names] : groups) {
        CrossingReport r;
        r.rule = "Setup_trace";
        r.id = "INFO-TRACE-" + std::to_string(ordinal++);
        r.trace_issues = issues;
        r.category = ViolationCategory::Info;
        r.severity = Severity::Info;
        r.relationship = "not_applicable";
        r.source_signal = "bit routes";
        r.dest_signal = "FF inputs and outputs";
        r.path = std::move(names);
        r.rationale = "Incomplete bit evidence at " + std::to_string(r.path.size()) +
                      (r.path.size() == 1 ? " endpoint." : " endpoints.");
        r.recommendation = "[Setup_trace]";
        if (issues & TraceGap::feedback) {
            r.rationale += " The walk revisited an active signal (possible combinational feedback).";
            r.recommendation += " Inspect feedback and mutually exclusive controls on the input cone.";
        }
        if (issues & TraceGap::origins) {
            r.rationale += " A projection exceeded the " + std::to_string(TraceGap::maxOrigins) + " bit-route limit.";
            r.recommendation += " Check the high-fan-in expression and isolate the relevant bit slices.";
        }
        if (issues & TraceGap::traversal) {
            r.rationale +=
                " The walk reached the " + std::to_string(TraceGap::maxExpansions) + " signal expansion limit.";
            r.recommendation += " Rerun on the smallest enclosing hierarchy that preserves the clock crossing.";
        }
        bool coarse = false;
        for (auto limit : TraceGap::storageLimits) {
            if (issues & limit.bit) {
                r.rationale +=
                    " A memory write exceeded the " + std::to_string(limit.limit) + " " + limit.label + " limit.";
                coarse = true;
            }
        }
        if (coarse)
            r.recommendation +=
                " Check the address, write mask and column selects. Whole-word dependencies may include unrelated bits.";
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

std::vector<FFEdge> ConnectivityBuilder::releaseEdges() {
    return std::exchange(edges_, {});
}

} // namespace sv_cdccheck
