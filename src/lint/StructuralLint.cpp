#include "lint/LintRules.h"

#include "ContinuousAssignment.h"
#include "RtlLintUtil.h"

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/Expression.h>
#include <slang/ast/Statement.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/CallExpression.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/expressions/SelectExpressions.h>
#include <slang/ast/statements/MiscStatements.h>
#include <slang/ast/symbols/AttributeSymbol.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/ParameterSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/symbols/SubroutineSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <slang/ast/types/AllTypes.h>
#include <slang/syntax/AllSyntax.h>

#include <fmt/core.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace connect {

namespace {

using namespace slang::ast;
using namespace lintutil;
using EK = ExpressionKind;

using Ranges = std::vector<std::pair<uint32_t, uint32_t>>;

const Expression& unwrapConversions(const Expression& expr) {
    const Expression* e = &expr;
    while (e->kind == EK::Conversion && e->as<ConversionExpression>().isImplicit())
        e = &e->as<ConversionExpression>().operand();
    return *e;
}

// Bits of [0, width) not covered by `ranges`, as maximal [lo, hi] runs.
Ranges uncovered(Ranges ranges, uint32_t width) {
    std::sort(ranges.begin(), ranges.end());
    Ranges gaps;
    uint32_t next = 0;
    for (const auto& [lo, hi] : ranges) {
        if (lo > next)
            gaps.emplace_back(next, lo - 1);
        next = std::max<uint32_t>(next, hi + 1);
    }
    if (next < width)
        gaps.emplace_back(next, width - 1);
    return gaps;
}

bool overlaps(const Ranges& ranges, uint32_t lo, uint32_t hi) {
    return std::any_of(ranges.begin(), ranges.end(),
                       [&](const auto& r) { return std::max(r.first, lo) <= std::min(r.second, hi); });
}

std::string bitsText(const Ranges& gaps) {
    std::string text;
    for (const auto& [lo, hi] : gaps) {
        if (!text.empty())
            text += ", ";
        text += lo == hi ? fmt::format("{}", lo) : fmt::format("{}:{}", hi, lo);
    }
    return text;
}

// A plain bit vector: packed arrays of scalars (no structs, unions, enums).
bool isPlainVector(const Type& type) {
    const auto& canonical = type.getCanonicalType();
    if (canonical.kind == SymbolKind::ScalarType)
        return true;
    if (canonical.kind != SymbolKind::PackedArrayType)
        return false;
    return isPlainVector(canonical.as<PackedArrayType>().elementType);
}

// A symbol declared at module scope: in an instance body or a generate block.
bool isModuleScoped(const Symbol& symbol) {
    const auto* scope = symbol.getParentScope();
    if (!scope)
        return false;
    const auto kind = scope->asSymbol().kind;
    return kind == SymbolKind::InstanceBody || kind == SymbolKind::GenerateBlock;
}

bool isWithin(const Symbol& symbol, const Scope& outer) {
    for (const auto* scope = symbol.getParentScope(); scope; scope = scope->asSymbol().getParentScope()) {
        if (scope == &outer)
            return true;
        if (scope->asSymbol().kind == SymbolKind::InstanceBody)
            break;
    }
    return false;
}

// resolveSlice() keeps narrowing after a non-constant select widened the base
// (m[i][31:0] would name bits 31:0 of the whole array). Stop narrowing at the
// first non-constant selector so the slice always covers every bit it may name.
std::optional<Slice> stableSlice(const Expression& expr, bool& widened) {
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
        return wholeSlice(expr.as<ValueExpressionBase>().symbol);
    case EK::Conversion:
        return stableSlice(expr.as<ConversionExpression>().operand(), widened);
    case EK::ElementSelect:
    case EK::RangeSelect:
    case EK::MemberAccess: {
        const Expression* value = nullptr;
        bool constant = true;
        if (expr.kind == EK::ElementSelect) {
            const auto& select = expr.as<ElementSelectExpression>();
            value = &select.value();
            constant = isConstantExpr(select.selector());
        } else if (expr.kind == EK::RangeSelect) {
            const auto& select = expr.as<RangeSelectExpression>();
            value = &select.value();
            constant = isConstantExpr(select.left()) && isConstantExpr(select.right());
        } else {
            value = &expr.as<MemberAccessExpression>().value();
        }
        auto base = stableSlice(*value, widened);
        if (!base || widened)
            return base;
        if (!constant) {
            widened = true;
            return base;
        }
        return resolveSlice(expr);
    }
    default:
        return std::nullopt;
    }
}

std::optional<Slice> stableSlice(const Expression& expr) {
    bool widened = false;
    return stableSlice(expr, widened);
}

void stableTargets(const Expression& expr, std::vector<Slice>& out) {
    if (expr.kind == EK::Concatenation) {
        for (const auto* operand : expr.as<ConcatenationExpression>().operands()) {
            if (operand)
                stableTargets(*operand, out);
        }
        return;
    }
    if (auto slice = stableSlice(expr))
        out.push_back(*slice);
}

// ---- per-fragment reference collection --------------------------------------

struct Write {
    Slice slice;
    const AssignmentExpression* assign;
};

// Collects the bits an AST fragment reads and writes. Lvalue positions do not
// count as reads, except for compound assignments and selector indices.
class RefCollector : public ASTVisitor<RefCollector, true, true> {
public:
    std::vector<Slice> reads;
    std::vector<Slice> exactReads; // reads whose bits are known, not widened
    std::vector<Write> writes;
    std::vector<const HierarchicalValueExpression*> hierRefs;
    std::vector<const SubroutineSymbol*> calls;
    bool hasReturnValue = false;

    void handle(const AssignmentExpression& assign) {
        std::vector<Slice> targets;
        stableTargets(assign.left(), targets);
        collectSelectorRefs(assign.left(), reads);
        if (assign.left().kind == EK::Concatenation) {
            for (const auto* operand : assign.left().as<ConcatenationExpression>().operands()) {
                if (operand)
                    collectSelectorRefs(*operand, reads);
            }
        }
        for (const auto& target : targets)
            writes.push_back({target, &assign});
        if (const auto* hier = findHier(assign.left()))
            hierRefs.push_back(hier);
        if (assign.isCompound())
            collectAllRefs(assign.left(), reads);
        if (!assign.isLValueArg())
            assign.right().visit(*this);
    }
    void handle(const NamedValueExpression& named) {
        reads.push_back(wholeSlice(named.symbol));
        exactReads.push_back(reads.back());
    }
    void handle(const HierarchicalValueExpression& hier) {
        reads.push_back(wholeSlice(hier.symbol));
        exactReads.push_back(reads.back());
        hierRefs.push_back(&hier);
    }
    void handle(const ElementSelectExpression& select) { selectChain(select); }
    void handle(const RangeSelectExpression& select) { selectChain(select); }
    void handle(const MemberAccessExpression& access) { selectChain(access); }
    void handle(const CallExpression& call) {
        if (const auto* const* sub = std::get_if<const SubroutineSymbol*>(&call.subroutine); sub && *sub)
            calls.push_back(*sub);
        visitDefault(call);
    }
    void handle(const ReturnStatement& ret) {
        hasReturnValue |= ret.expr != nullptr;
        visitDefault(ret);
    }
    void handle(const VariableDeclStatement& decl) {
        if (const auto* init = decl.symbol.getInitializer())
            init->visit(*this);
    }

private:
    template <typename T> void selectChain(const T& select) {
        bool widened = false;
        if (auto slice = stableSlice(select, widened)) {
            reads.push_back(*slice);
            if (!widened)
                exactReads.push_back(*slice);
            collectSelectorRefs(select, reads);
            if (const auto* hier = findHier(select))
                hierRefs.push_back(hier);
        } else {
            visitDefault(select);
        }
    }
    static const HierarchicalValueExpression* findHier(const Expression& expr) {
        const Expression* e = &expr;
        while (true) {
            switch (e->kind) {
            case EK::ElementSelect:
                e = &e->as<ElementSelectExpression>().value();
                break;
            case EK::RangeSelect:
                e = &e->as<RangeSelectExpression>().value();
                break;
            case EK::MemberAccess:
                e = &e->as<MemberAccessExpression>().value();
                break;
            case EK::Conversion:
                e = &e->as<ConversionExpression>().operand();
                break;
            case EK::HierarchicalValue:
                return &e->as<HierarchicalValueExpression>();
            default:
                return nullptr;
            }
        }
    }
};

// ---- tristate enable exclusivity --------------------------------------------

// Small boolean enable expressions over at most 16 leaf bits, so two
// tristate enables can be checked for a common true assignment.
class EnableModel {
public:
    bool addLeaves(const Expression& expr) {
        if (constantInt(expr))
            return true;
        switch (expr.kind) {
        case EK::NamedValue:
        case EK::ElementSelect:
        case EK::RangeSelect:
        case EK::MemberAccess: {
            auto slice = resolveSlice(expr);
            std::vector<Slice> selectors;
            collectSelectorRefs(expr, selectors);
            if (!slice || slice->width() > 8 || !selectors.empty())
                return false;
            // One leaf per symbol bit, so `sel` and `sel[1]` share a variable.
            for (uint32_t bit = slice->lo; bit <= slice->hi; ++bit) {
                if (!indexOf(slice->sym, bit))
                    leaves_.push_back({slice->sym, bit, bits_++});
            }
            return bits_ <= 16;
        }
        case EK::Conversion:
            return addLeaves(expr.as<ConversionExpression>().operand());
        case EK::UnaryOp:
            return addLeaves(expr.as<UnaryExpression>().operand());
        case EK::BinaryOp:
            return addLeaves(expr.as<BinaryExpression>().left()) && addLeaves(expr.as<BinaryExpression>().right());
        default:
            return false;
        }
    }

    // True when some leaf assignment enables every (condition, polarity)
    // driver at once, or when a condition cannot be evaluated.
    bool jointlyEnabled(const std::vector<std::pair<const Expression*, bool>>& enables) const {
        for (uint64_t value = 0; value < (uint64_t(1) << bits_); ++value) {
            bool all = true;
            for (const auto& [expr, positive] : enables) {
                auto result = evaluate(*expr, value);
                if (!result)
                    return true;
                if ((*result != 0) != positive) {
                    all = false;
                    break;
                }
            }
            if (all)
                return true;
        }
        return false;
    }

private:
    struct Leaf {
        const ValueSymbol* sym;
        uint32_t bit;
        uint32_t offset;
    };
    std::vector<Leaf> leaves_;
    uint32_t bits_ = 0;

    std::optional<uint32_t> indexOf(const ValueSymbol* sym, uint32_t bit) const {
        for (const auto& leaf : leaves_) {
            if (leaf.sym == sym && leaf.bit == bit)
                return leaf.offset;
        }
        return std::nullopt;
    }
    static uint64_t mask(const Expression& e) {
        const uint32_t width = e.type ? bitstreamWidth(*e.type) : 64;
        return width >= 64 ? ~uint64_t(0) : (uint64_t(1) << width) - 1;
    }
    std::optional<uint64_t> evaluate(const Expression& expr, uint64_t value) const {
        if (auto c = constantInt(expr))
            return static_cast<uint64_t>(*c) & mask(expr);
        switch (expr.kind) {
        case EK::NamedValue:
        case EK::ElementSelect:
        case EK::RangeSelect:
        case EK::MemberAccess: {
            auto slice = resolveSlice(expr);
            if (!slice)
                return std::nullopt;
            uint64_t result = 0;
            for (uint32_t bit = slice->lo; bit <= slice->hi; ++bit) {
                auto offset = indexOf(slice->sym, bit);
                if (!offset)
                    return std::nullopt;
                result |= ((value >> *offset) & 1) << (bit - slice->lo);
            }
            return result;
        }
        case EK::Conversion:
            if (auto v = evaluate(expr.as<ConversionExpression>().operand(), value))
                return *v & mask(expr);
            return std::nullopt;
        case EK::UnaryOp: {
            const auto& unary = expr.as<UnaryExpression>();
            auto v = evaluate(unary.operand(), value);
            if (!v)
                return std::nullopt;
            const uint64_t m = mask(unary.operand());
            switch (unary.op) {
            case UnaryOperator::LogicalNot:
                return *v == 0 ? 1 : 0;
            case UnaryOperator::BitwiseNot:
                return ~*v & mask(expr);
            case UnaryOperator::BitwiseAnd:
                return (*v & m) == m ? 1 : 0;
            case UnaryOperator::BitwiseOr:
                return *v != 0 ? 1 : 0;
            case UnaryOperator::BitwiseNand:
                return (*v & m) == m ? 0 : 1;
            case UnaryOperator::BitwiseNor:
                return *v != 0 ? 0 : 1;
            default:
                return std::nullopt;
            }
        }
        case EK::BinaryOp: {
            const auto& binary = expr.as<BinaryExpression>();
            auto l = evaluate(binary.left(), value);
            auto r = evaluate(binary.right(), value);
            if (!l || !r)
                return std::nullopt;
            switch (binary.op) {
            case BinaryOperator::BinaryAnd:
                return *l & *r;
            case BinaryOperator::BinaryOr:
                return *l | *r;
            case BinaryOperator::BinaryXor:
                return (*l ^ *r) & mask(expr);
            case BinaryOperator::BinaryXnor:
                return ~(*l ^ *r) & mask(expr);
            case BinaryOperator::LogicalAnd:
                return (*l && *r) ? 1 : 0;
            case BinaryOperator::LogicalOr:
                return (*l || *r) ? 1 : 0;
            case BinaryOperator::Equality:
            case BinaryOperator::CaseEquality:
                return *l == *r ? 1 : 0;
            case BinaryOperator::Inequality:
            case BinaryOperator::CaseInequality:
                return *l != *r ? 1 : 0;
            default:
                return std::nullopt;
            }
        }
        default:
            return std::nullopt;
        }
    }
};

// True when a 'z literal can reach the value of `expr`: directly, through a
// conditional arm, or as a concatenation member. A 'z compared against
// (`pin === 1'bz`) yields a 0/1 result, not a high-impedance drive.
bool drivesHighZ(const Expression& expr) {
    const auto& e = unwrapConversions(expr);
    switch (e.kind) {
    case EK::IntegerLiteral:
    case EK::UnbasedUnsizedIntegerLiteral:
        return containsHighZ(e);
    case EK::ConditionalOp: {
        const auto& cond = e.as<ConditionalExpression>();
        return drivesHighZ(cond.left()) || drivesHighZ(cond.right());
    }
    case EK::Concatenation:
        for (const auto* operand : e.as<ConcatenationExpression>().operands()) {
            if (operand && drivesHighZ(*operand))
                return true;
        }
        return false;
    case EK::Replication:
        return drivesHighZ(e.as<ReplicationExpression>().concat());
    default:
        return false;
    }
}

// `en ? data : 'z` or `en ? 'z : data`: the condition, and true when the
// driver is enabled while the condition holds. nullopt for any other form.
std::optional<std::pair<const Expression*, bool>> tristateEnable(const Expression& rhs) {
    const auto& e = unwrapConversions(rhs);
    if (e.kind != EK::ConditionalOp)
        return std::nullopt;
    const auto& cond = e.as<ConditionalExpression>();
    if (cond.conditions.size() != 1 || cond.conditions[0].pattern)
        return std::nullopt;
    const bool leftZ = drivesHighZ(cond.left());
    const bool rightZ = drivesHighZ(cond.right());
    if (leftZ == rightZ)
        return std::nullopt;
    return std::make_pair(cond.conditions[0].expr, rightZ);
}

// ---- VHDL reserved words (not SystemVerilog keywords) -----------------------

bool isVhdlReserved(std::string_view name) {
    static const std::unordered_set<std::string> words = {
        "abs",       "access",  "after",    "alias",    "all",      "architecture", "array",
        "attribute", "block",   "body",     "buffer",   "bus",      "component",    "configuration",
        "constant",  "downto",  "elsif",    "entity",   "exit",     "file",         "generic",
        "group",     "guarded", "impure",   "in",       "inertial", "is",           "label",
        "linkage",   "literal", "loop",     "map",      "mod",      "next",         "of",
        "on",        "open",    "others",   "out",      "port",     "postponed",    "procedure",
        "process",   "range",   "record",   "register", "reject",   "rem",          "report",
        "rol",       "ror",     "select",   "severity", "shared",   "signal",       "sla",
        "sll",       "sra",     "srl",      "subtype",  "then",     "to",           "transport",
        "units",     "until",   "variable", "vmode",    "vprop",    "vunit",        "when",
        "fairness"};
    std::string lower(name);
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    return words.contains(lower);
}

// ---- the structural linter ---------------------------------------------------

enum class DriveKind { Continuous, Clocked, Combinational, Other, Port };

struct DriveRec {
    uint32_t lo, hi;
    DriveKind kind;
    const void* process; // source construct; generate copies share it
    const Expression* rhs;
    slang::SourceLocation location;
};

class StructuralLinter {
public:
    explicit StructuralLinter(Compilation& compilation) : compilation_(compilation) {}

    void visitHierarchy(const InstanceSymbol& top) {
        std::vector<const InstanceSymbol*> queue{&top};
        while (!queue.empty()) {
            const auto* instance = queue.back();
            queue.pop_back();
            BodyState state;
            state.path = instance->getHierarchicalPath();
            state.body = &instance->body;
            scanScope(instance->body, state, queue);
            analyzeBody(state);
        }
    }

    void visitPackages() {
        for (const auto* package : compilation_.getPackages()) {
            if (!package)
                continue;
            for (const auto& member : package->members()) {
                if (member.kind == SymbolKind::Subroutine)
                    checkSubroutine(member.as<SubroutineSymbol>(), std::string(package->name), false);
            }
        }
    }

    std::vector<Issue> finish() {
        reportCalledRecursion();
        std::stable_sort(issues_.begin(), issues_.end(), [](const Issue& a, const Issue& b) {
            return std::tie(a.ruleId, a.port.instancePath, a.port.portName) <
                   std::tie(b.ruleId, b.port.instancePath, b.port.portName);
        });
        return std::move(issues_);
    }

private:
    struct PendingInout {
        const InstanceSymbol* child;
        const PortSymbol* port;
        const ValueSymbol* net;
        slang::SourceLocation location;
    };

    struct BodyState {
        std::string path;
        const InstanceBodySymbol* body = nullptr;
        std::unordered_map<const ValueSymbol*, Ranges> reads;      // may over-approximate
        std::unordered_map<const ValueSymbol*, Ranges> exactReads; // bits known to be read
        std::unordered_map<const ValueSymbol*, std::unordered_set<const void*>> readers;
        std::unordered_map<const ValueSymbol*, std::vector<DriveRec>> drives;
        std::unordered_map<const ValueSymbol*, int> touches;
        std::vector<const ValueSymbol*> declared; // module-scope variables and nets
        std::vector<PendingInout> inouts;
    };

    Compilation& compilation_;
    std::vector<Issue> issues_;
    std::set<std::tuple<std::string, std::string, uint32_t, size_t>> reported_;
    svlens::ContinuousAssignmentCache continuous_;
    SummaryScope summaryScope_;
    std::map<std::pair<const InstanceBodySymbol*, const ValueSymbol*>, bool> inoutDrives_;
    std::unordered_set<const SubroutineSymbol*> runtimeCalls_; // called from design logic
    std::vector<std::pair<const SubroutineSymbol*, std::string>> recursive_;

    void reportCalledRecursion() {
        std::vector<const SubroutineSymbol*> stack(runtimeCalls_.begin(), runtimeCalls_.end());
        while (!stack.empty()) {
            const auto* sub = stack.back();
            stack.pop_back();
            RefCollector refs;
            sub->getBody().visit(refs);
            for (const auto* callee : refs.calls) {
                if (runtimeCalls_.insert(callee).second)
                    stack.push_back(callee);
            }
        }
        for (const auto& [sub, path] : recursive_) {
            if (!runtimeCalls_.contains(sub))
                continue;
            const std::string name(sub->name);
            report("recursive-function", path, name, sub->location,
                   fmt::format("'{}' calls itself; recursion is not synthesizable unless elaboration can unroll "
                               "it to a constant depth",
                               name));
        }
    }

    void report(const std::string& rule, const std::string& scope, const std::string& name,
                slang::SourceLocation location, std::string detail) {
        const uint32_t buffer = location.valid() ? location.buffer().getId() : 0;
        const size_t offset = location.valid() ? location.offset() : 0;
        if (!reported_.emplace(rule, name, buffer, offset).second)
            return;
        issues_.push_back(makeLintIssue(rule, scope, name, location, std::move(detail)));
    }

    // Merges one collected fragment into the body state.
    void absorb(const RefCollector& refs, BodyState& state, DriveKind kind, const void* process) {
        for (const auto& read : refs.reads) {
            state.reads[read.sym].emplace_back(read.lo, read.hi);
            state.readers[read.sym].insert(process);
            ++state.touches[read.sym];
        }
        for (const auto& read : refs.exactReads)
            state.exactReads[read.sym].emplace_back(read.lo, read.hi);
        for (const auto& write : refs.writes) {
            state.drives[write.slice.sym].push_back({write.slice.lo, write.slice.hi, kind, process,
                                                     write.assign->isLValueArg() ? nullptr : &write.assign->right(),
                                                     write.assign->sourceRange.start()});
            ++state.touches[write.slice.sym];
        }
        for (const auto* hier : refs.hierRefs)
            checkHierarchicalReference(*hier, state.path);
        runtimeCalls_.insert(refs.calls.begin(), refs.calls.end());
    }

    void scanScope(const Scope& scope, BodyState& state, std::vector<const InstanceSymbol*>& queue) {
        for (const auto& member : scope.members()) {
            if (const auto* assign = continuous_(member)) {
                RefCollector refs;
                assign->visit(refs);
                absorb(refs, state, DriveKind::Continuous, assign);
                if (member.kind == SymbolKind::Net)
                    state.declared.push_back(&member.as<ValueSymbol>());
                continue;
            }
            switch (member.kind) {
            case SymbolKind::Variable:
            case SymbolKind::Net:
                declare(member.as<ValueSymbol>(), state);
                break;
            case SymbolKind::ProceduralBlock: {
                const auto& block = member.as<ProceduralBlockSymbol>();
                DriveKind kind = DriveKind::Other;
                switch (classify(block)) {
                case BlockKind::Clocked:
                    kind = DriveKind::Clocked;
                    break;
                case BlockKind::Combinational:
                    kind = DriveKind::Combinational;
                    break;
                default:
                    break;
                }
                RefCollector refs;
                block.getBody().visit(refs);
                const void* process =
                    block.getSyntax() ? static_cast<const void*>(block.getSyntax()) : static_cast<const void*>(&block);
                absorb(refs, state, kind, process);
                break;
            }
            case SymbolKind::StatementBlock:
                checkShadowing(member.as<StatementBlockSymbol>(), state.path);
                break;
            case SymbolKind::Subroutine: {
                const auto& sub = member.as<SubroutineSymbol>();
                checkSubroutine(sub, state.path, true);
                checkShadowing(sub, state.path);
                RefCollector refs;
                sub.getBody().visit(refs);
                // Module state a function body touches still counts for the module.
                std::erase_if(refs.writes, [&](const Write& w) { return isWithin(*w.slice.sym, sub); });
                std::erase_if(refs.reads, [&](const Slice& r) { return isWithin(*r.sym, sub); });
                refs.calls.clear(); // calls made by a function count only once it is called
                absorb(refs, state, DriveKind::Other, &sub);
                break;
            }
            case SymbolKind::DefParam:
                report("defparam", state.path, "defparam", member.location,
                       "defparam overrides a parameter from outside its instance; pass it with #(.NAME(value)) "
                       "at the instantiation instead");
                break;
            case SymbolKind::Instance: {
                const auto& child = member.as<InstanceSymbol>();
                scanInstance(child, state);
                queue.push_back(&child);
                break;
            }
            case SymbolKind::InstanceArray:
                for (const auto* element : member.as<InstanceArraySymbol>().elements) {
                    if (element && element->kind == SymbolKind::Instance) {
                        scanInstance(element->as<InstanceSymbol>(), state);
                        queue.push_back(&element->as<InstanceSymbol>());
                    }
                }
                break;
            case SymbolKind::GenerateBlock: {
                const auto& block = member.as<GenerateBlockSymbol>();
                if (!block.isUninstantiated) {
                    checkShadowing(block, state.path);
                    scanScope(block, state, queue);
                }
                break;
            }
            case SymbolKind::GenerateBlockArray:
                for (const auto* entry : member.as<GenerateBlockArraySymbol>().entries) {
                    if (entry && !entry->isUninstantiated) {
                        checkShadowing(*entry, state.path);
                        scanScope(*entry, state, queue);
                    }
                }
                break;
            default:
                break;
            }
        }
    }

    void declare(const ValueSymbol& value, BodyState& state) {
        state.declared.push_back(&value);
        if (value.kind != SymbolKind::Variable)
            return;
        if (const auto* init = value.getInitializer()) {
            RefCollector refs;
            init->visit(refs);
            absorb(refs, state, DriveKind::Other, &value);
            const auto whole = wholeSlice(value);
            state.drives[&value].push_back({whole.lo, whole.hi, DriveKind::Other, &value, init, value.location});
        }
    }

    // ---- instances ----

    void scanInstance(const InstanceSymbol& child, BodyState& state) {
        if (!child.isModule())
            return;
        checkPositional(child, state.path);
        for (const auto* connection : child.getPortConnections()) {
            if (!connection || connection->port.kind != SymbolKind::Port)
                continue;
            const auto& port = connection->port.as<PortSymbol>();
            const auto* expr = connection->getExpression();
            if (!expr)
                continue;
            RefCollector refs;
            expr->visit(refs);
            if (port.direction == ArgumentDirection::InOut) {
                // An inout connection also drives the outer net.
                const auto& actual =
                    unwrapConversions(expr->kind == EK::Assignment ? expr->as<AssignmentExpression>().left() : *expr);
                auto slice = stableSlice(actual);
                const bool drives = childDrivesInout(child, port, 0);
                if (!drives)
                    refs.writes.clear(); // a passive inout only reads the outer net
                if (slice && drives)
                    state.drives[slice->sym].push_back(
                        {slice->lo, slice->hi, DriveKind::Port, &child, nullptr, expr->sourceRange.start()});
                if (actual.kind == EK::NamedValue)
                    state.inouts.push_back(
                        {&child, &port, &actual.as<NamedValueExpression>().symbol, actual.sourceRange.start()});
            }
            absorb(refs, state, DriveKind::Port, &child);
            checkRangeOrder(child, port, *expr, state.path);
        }
    }

    // False only when the child body provably never drives the net behind its
    // inout `port` (no assignment, output connection or driving grandchild).
    bool childDrivesInout(const InstanceSymbol& child, const PortSymbol& port, int depth) {
        if (!port.internalSymbol || !port.internalSymbol->isValue() || depth > 16)
            return true;
        const auto& net = port.internalSymbol->as<ValueSymbol>();
        const auto key = std::make_pair(&child.body, &net);
        if (auto it = inoutDrives_.find(key); it != inoutDrives_.end())
            return it->second;
        inoutDrives_[key] = true; // cycles: stay conservative
        const bool drives = scopeDrives(child.body, net, depth);
        inoutDrives_[key] = drives;
        return drives;
    }

    bool scopeDrives(const Scope& scope, const ValueSymbol& net, int depth) {
        auto writes = [&](const RefCollector& refs) {
            return std::any_of(refs.writes.begin(), refs.writes.end(),
                               [&](const Write& w) { return w.slice.sym == &net; });
        };
        auto mentions = [&](const Expression& expr) {
            RefCollector refs;
            expr.visit(refs);
            return writes(refs) ||
                   std::any_of(refs.reads.begin(), refs.reads.end(), [&](const Slice& r) { return r.sym == &net; });
        };
        auto instanceDrives = [&](const InstanceSymbol& inst) {
            if (!inst.isModule())
                return true;
            for (const auto* connection : inst.getPortConnections()) {
                if (!connection || connection->port.kind != SymbolKind::Port)
                    continue;
                const auto& port = connection->port.as<PortSymbol>();
                const auto* expr = connection->getExpression();
                if (!expr || port.direction == ArgumentDirection::In || !mentions(*expr))
                    continue;
                if (port.direction != ArgumentDirection::InOut || childDrivesInout(inst, port, depth + 1))
                    return true;
            }
            return false;
        };
        for (const auto& member : scope.members()) {
            if (const auto* assign = continuous_(member)) {
                RefCollector refs;
                assign->visit(refs);
                if (writes(refs))
                    return true;
                continue;
            }
            switch (member.kind) {
            case SymbolKind::Variable:
            case SymbolKind::Net:
                if (&member == &net && member.as<ValueSymbol>().getInitializer())
                    return true;
                break;
            case SymbolKind::ProceduralBlock: {
                RefCollector refs;
                member.as<ProceduralBlockSymbol>().getBody().visit(refs);
                if (writes(refs))
                    return true;
                break;
            }
            case SymbolKind::Subroutine: {
                RefCollector refs;
                member.as<SubroutineSymbol>().getBody().visit(refs);
                if (writes(refs))
                    return true;
                break;
            }
            case SymbolKind::Instance:
                if (instanceDrives(member.as<InstanceSymbol>()))
                    return true;
                break;
            case SymbolKind::InstanceArray:
                for (const auto* element : member.as<InstanceArraySymbol>().elements) {
                    if (element && element->kind == SymbolKind::Instance &&
                        instanceDrives(element->as<InstanceSymbol>()))
                        return true;
                }
                break;
            case SymbolKind::GenerateBlock:
                if (!member.as<GenerateBlockSymbol>().isUninstantiated &&
                    scopeDrives(member.as<GenerateBlockSymbol>(), net, depth))
                    return true;
                break;
            case SymbolKind::GenerateBlockArray:
                for (const auto* entry : member.as<GenerateBlockArraySymbol>().entries) {
                    if (entry && !entry->isUninstantiated && scopeDrives(*entry, net, depth))
                        return true;
                }
                break;
            case SymbolKind::PrimitiveInstance:
                for (const auto* expr : member.as<PrimitiveInstanceSymbol>().getPortConnections()) {
                    if (expr && mentions(*expr))
                        return true;
                }
                break;
            case SymbolKind::NetAlias:
            case SymbolKind::Unknown:
            case SymbolKind::UninstantiatedDef:
                return true; // aliases and black boxes may drive it
            default:
                break;
            }
        }
        return false;
    }

    void checkPositional(const InstanceSymbol& child, const std::string& path) {
        namespace syn = slang::syntax;
        const auto* syntax = child.getSyntax();
        if (!syntax || syntax->kind != syn::SyntaxKind::HierarchicalInstance)
            return;
        const auto& inst = syntax->as<syn::HierarchicalInstanceSyntax>();
        size_t ordered = 0;
        for (const auto* conn : inst.connections) {
            if (conn && conn->kind == syn::SyntaxKind::OrderedPortConnection)
                ++ordered;
        }
        const std::string name(child.name);
        if (ordered > 0 && child.body.getPortList().size() >= 2) {
            report("positional-port-connection", path, name, child.location,
                   fmt::format("instance '{}' of '{}' connects {} port(s) by position; a reordered port list "
                               "silently swaps them, connect by name (.port(signal))",
                               name, child.getDefinition().name, ordered));
        }
        if (!inst.parent || inst.parent->kind != syn::SyntaxKind::HierarchyInstantiation)
            return;
        const auto& parent = inst.parent->as<syn::HierarchyInstantiationSyntax>();
        if (!parent.parameters)
            return;
        size_t orderedParams = 0;
        for (const auto* param : parent.parameters->parameters) {
            if (param && param->kind == syn::SyntaxKind::OrderedParamAssignment)
                ++orderedParams;
        }
        size_t portParams = 0;
        for (const auto* param : child.body.getParameters()) {
            if (param && param->isPortParam())
                ++portParams;
        }
        if (orderedParams > 0 && portParams >= 2) {
            report("positional-parameter", path, name, parent.parameters->getFirstToken().location(),
                   fmt::format("instance '{}' of '{}' overrides {} parameter(s) by position; a reordered "
                               "parameter list silently binds the wrong value, use #(.NAME(value))",
                               name, child.getDefinition().name, orderedParams));
        }
    }

    // Direction of a type's outermost packed range, if it spans several bits.
    static std::optional<bool> descending(const Type& type) {
        const auto& canonical = type.getCanonicalType();
        if (canonical.kind != SymbolKind::PackedArrayType)
            return std::nullopt;
        const auto range = canonical.as<PackedArrayType>().range;
        if (range.left == range.right)
            return std::nullopt;
        return range.left > range.right;
    }

    void checkRangeOrder(const InstanceSymbol& child, const PortSymbol& port, const Expression& expr,
                         const std::string& path) {
        const Expression* actual = &expr;
        if (actual->kind == EK::Assignment)
            actual = &actual->as<AssignmentExpression>().left();
        actual = &unwrapConversions(*actual);
        // A part-select `a[3:0]` keeps the bit order of `a`'s declaration.
        const Expression* base = actual;
        if (base->kind == EK::RangeSelect) {
            if (!actual->type || bitstreamWidth(*actual->type) < 2)
                return;
            base = &unwrapConversions(base->as<RangeSelectExpression>().value());
        }
        if (base->kind != EK::NamedValue || !port.internalSymbol || !port.internalSymbol->isValue())
            return;
        const auto& outer = base->as<NamedValueExpression>().symbol;
        const auto& innerType = port.internalSymbol->as<ValueSymbol>().getType();
        const auto outerDir = descending(outer.getType());
        const auto innerDir = descending(innerType);
        if (!outerDir || !innerDir || *outerDir == *innerDir)
            return;
        auto rangeText = [](const Type& type) {
            const auto range = type.getCanonicalType().as<PackedArrayType>().range;
            return fmt::format("[{}:{}]", range.left, range.right);
        };
        report("port-range-order", path, std::string(child.name) + "." + std::string(port.name),
               actual->sourceRange.start(),
               fmt::format("'{}' {} is connected to port '{}' {} of instance '{}': the bit order is reversed "
                           "across the port, so the MSB lands on the LSB",
                           outer.name, rangeText(outer.getType()), port.name, rangeText(innerType), child.name));
    }

    // ---- hierarchical references ----

    void checkHierarchicalReference(const HierarchicalValueExpression& hier, const std::string& path) {
        if (hier.ref.isViaIfacePort())
            return;
        bool crossesInstance = false;
        for (const auto& element : hier.ref.path) {
            const auto& symbol = *element.symbol;
            // Members of interface instances are meant to be reached by name.
            crossesInstance |= symbol.kind == SymbolKind::Root ||
                               (symbol.kind == SymbolKind::Instance && symbol.as<InstanceSymbol>().isModule());
        }
        if (!crossesInstance)
            return;
        report("hierarchical-reference", path, std::string(hier.symbol.name), hier.sourceRange.start(),
               fmt::format("'{}' is accessed through a hierarchical reference into another instance; route it "
                           "through a port so synthesis and equivalence tools see the connection",
                           hier.symbol.name));
    }

    // ---- local scopes: shadowing ----

    void checkShadowing(const Scope& local, const std::string& path) {
        for (const auto& member : local.members()) {
            if (member.kind == SymbolKind::StatementBlock) {
                checkShadowing(member.as<StatementBlockSymbol>(), path);
                continue;
            }
            const bool inGenerate = local.asSymbol().kind == SymbolKind::GenerateBlock;
            if (member.name.empty() ||
                (member.kind != SymbolKind::Variable && member.kind != SymbolKind::FormalArgument &&
                 !(inGenerate && member.kind == SymbolKind::Net)))
                continue;
            if (local.asSymbol().kind == SymbolKind::Subroutine &&
                &member == local.asSymbol().as<SubroutineSymbol>().returnValVar)
                continue;
            for (const auto* scope = local.asSymbol().getParentScope(); scope;
                 scope = scope->asSymbol().getParentScope()) {
                const auto* hidden = scope->find(member.name);
                if (hidden && hidden != &member &&
                    (hidden->kind == SymbolKind::Variable || hidden->kind == SymbolKind::Net ||
                     hidden->kind == SymbolKind::Parameter)) {
                    report("name-shadowing", path, std::string(member.name), member.location,
                           fmt::format("local '{}' hides the enclosing declaration of the same name; references "
                                       "inside the block silently bind to the local",
                                       member.name));
                    break;
                }
                if (scope->asSymbol().kind == SymbolKind::InstanceBody)
                    break;
            }
        }
    }

    // ---- subroutines ----

    void checkSubroutine(const SubroutineSymbol& sub, const std::string& path, bool inModule) {
        RefCollector refs;
        sub.getBody().visit(refs);
        const std::string name(sub.name);

        // Reported in finish(), and only when design logic calls it: a
        // recursive constant function used in a parameter or range is fine.
        if (callsItself(sub))
            recursive_.emplace_back(&sub, path);

        if (sub.subroutineKind == SubroutineKind::Function && inModule) {
            for (const auto& write : refs.writes) {
                const auto& sym = *write.slice.sym;
                if (isWithin(sym, sub) || !isModuleScoped(sym) ||
                    (sym.kind != SymbolKind::Variable && sym.kind != SymbolKind::Net))
                    continue;
                report("function-side-effect", path, name + "." + std::string(sym.name),
                       write.assign->sourceRange.start(),
                       fmt::format("function '{}' writes module-scope '{}' as a side effect; a function should "
                                   "only produce its return value",
                                   name, sym.name));
            }
            for (const auto& read : refs.reads) {
                const auto& sym = *read.sym;
                if (isWithin(sym, sub) || !isModuleScoped(sym) ||
                    (sym.kind != SymbolKind::Variable && sym.kind != SymbolKind::Net))
                    continue;
                report("function-reads-global", path, name + "." + std::string(sym.name), sub.location,
                       fmt::format("function '{}' reads module-scope '{}' directly instead of through an "
                                   "argument, so callers cannot see the dependency",
                                   name, sym.name));
            }
        }

        const auto* ret = sub.returnValVar;
        if (sub.subroutineKind != SubroutineKind::Function || !ret || refs.hasReturnValue || ret->getType().isVoid())
            return;
        Ranges assigned;
        for (const auto& write : refs.writes) {
            if (write.slice.sym == ret)
                assigned.emplace_back(write.slice.lo, write.slice.hi);
        }
        if (assigned.empty())
            return;
        const auto gaps = uncovered(assigned, bitstreamWidth(ret->getType()));
        if (!gaps.empty() && ret->getType().isIntegral()) {
            report("function-result-partial", path, name, sub.location,
                   fmt::format("bits [{}] of the result of function '{}' are never assigned", bitsText(gaps), name));
        }
        const auto* last = lastStatement(sub.getBody());
        if (!last || last->kind != StatementKind::ExpressionStatement)
            return;
        const auto& expr = last->as<ExpressionStatement>().expr;
        if (expr.kind != EK::Assignment)
            return;
        std::vector<TargetPart> targets;
        std::vector<Slice> controls;
        flattenTargets(expr.as<AssignmentExpression>().left(), 0, targets, controls);
        const bool toResultOrFormal = std::any_of(targets.begin(), targets.end(), [&](const auto& t) {
            return t.dst.sym == ret || t.dst.sym->kind == SymbolKind::FormalArgument;
        });
        if (!targets.empty() && !toResultOrFormal) {
            report("function-last-not-result", path, name, last->sourceRange.start(),
                   fmt::format("the last statement of function '{}' assigns '{}' instead of the function result", name,
                               targets.front().dst.sym->name));
        }
    }

    static const Statement* lastStatement(const Statement& body) {
        const Statement* s = &body;
        while (true) {
            if (s->kind == StatementKind::Block) {
                s = &s->as<BlockStatement>().body;
            } else if (s->kind == StatementKind::List) {
                const auto& list = s->as<StatementList>().list;
                if (list.empty())
                    return nullptr;
                s = list.back();
            } else {
                return s;
            }
        }
    }

    static bool callsItself(const SubroutineSymbol& sub) {
        std::vector<const SubroutineSymbol*> stack{&sub};
        std::unordered_set<const SubroutineSymbol*> seen{&sub};
        while (!stack.empty()) {
            const auto* current = stack.back();
            stack.pop_back();
            RefCollector refs;
            current->getBody().visit(refs);
            for (const auto* callee : refs.calls) {
                if (callee == &sub)
                    return true;
                if (seen.size() < 64 && seen.insert(callee).second)
                    stack.push_back(callee);
            }
        }
        return false;
    }

    // ---- per-body symbol analysis ----

    void analyzeBody(BodyState& state) {
        std::unordered_map<const ValueSymbol*, ArgumentDirection> ports;
        for (const auto* portSym : state.body->getPortList()) {
            if (portSym && portSym->kind == SymbolKind::Port) {
                const auto& port = portSym->as<PortSymbol>();
                if (port.internalSymbol && port.internalSymbol->isValue())
                    ports[&port.internalSymbol->as<ValueSymbol>()] = port.direction;
            }
        }

        for (const auto& inout : state.inouts) {
            const auto& net = *inout.net;
            if (net.kind != SymbolKind::Net || !isModuleScoped(net) || ports.contains(&net) || state.touches[&net] > 1)
                continue;
            report("floating-inout", state.path, std::string(net.name), inout.location,
                   fmt::format("inout '{}' of instance '{}' connects to net '{}', which has no other connection "
                               "and is not a port, so the pin floats",
                               inout.port->name, inout.child->name, net.name));
        }

        for (const auto* symbol : state.declared) {
            const auto portIt = ports.find(symbol);
            const std::optional<ArgumentDirection> dir =
                portIt == ports.end() ? std::nullopt : std::optional(portIt->second);
            checkDeclaration(*symbol, state.path);
            checkSymbol(*symbol, dir, state);
        }
    }

    void checkSymbol(const ValueSymbol& symbol, std::optional<ArgumentDirection> dir, BodyState& state) {
        const std::string name(symbol.name);
        const auto& type = symbol.getType();
        const auto& readRanges = state.reads[&symbol];
        const auto& drives = state.drives[&symbol];
        const uint32_t width = bitstreamWidth(type);
        const auto& path = state.path;
        // bitstreamWidth() caps huge memories; bit coverage is meaningless there.
        const bool exactWidth = type.isFixedSize() && type.getBitstreamWidth() == width;

        if (symbol.kind == SymbolKind::Net && symbol.as<NetSymbol>().isImplicit) {
            report("implicit-net", path, name, symbol.location,
                   fmt::format("'{}' is not declared, so it becomes an implicit 1-bit wire; declare it (and use "
                               "`default_nettype none to catch typos)",
                               name));
        }

        if (dir == ArgumentDirection::In && !drives.empty()) {
            report("input-port-driven", path, name, drives.front().location,
                   fmt::format("input port '{}' is also driven inside the module, so the net has two drivers", name));
        }

        if (dir == ArgumentDirection::In && width > 1 && isPlainVector(type) && !readRanges.empty()) {
            const auto gaps = uncovered(readRanges, width);
            if (!gaps.empty()) {
                report("input-bits-unread", path, name, symbol.location,
                       fmt::format("bits [{}] of input port '{}' are never read", bitsText(gaps), name));
            }
        }

        // Registered outputs feeding their own next state, and a comb block
        // accumulating into its own output, are idiomatic; flag outputs this
        // module drives combinationally and reads from some other process.
        std::unordered_set<const void*> combDrivers;
        for (const auto& d : drives) {
            if (d.kind == DriveKind::Continuous || d.kind == DriveKind::Combinational)
                combDrivers.insert(d.process);
        }
        const auto& readers = state.readers[&symbol];
        const bool readElsewhere = std::any_of(readers.begin(), readers.end(),
                                               [&](const void* reader) { return !combDrivers.contains(reader); });
        if (dir == ArgumentDirection::Out && !combDrivers.empty() && readElsewhere) {
            report("output-read-back", path, name, symbol.location,
                   fmt::format("output port '{}' is driven combinationally and read back inside the module; drive "
                               "an internal signal and use it for both the port and the internal logic",
                               name));
        }

        if (dir != ArgumentDirection::In && dir != ArgumentDirection::InOut && width > 1 && type.isIntegral() &&
            exactWidth && !drives.empty()) {
            Ranges driven;
            for (const auto& d : drives)
                driven.emplace_back(d.lo, d.hi);
            const auto gaps = uncovered(driven, width);
            bool undrivenUsed = dir == ArgumentDirection::Out;
            for (const auto& [lo, hi] : gaps)
                undrivenUsed |= overlaps(state.exactReads[&symbol], lo, hi);
            if (!gaps.empty() && undrivenUsed) {
                report("partially-driven", path, name, symbol.location,
                       fmt::format("bits [{}] of '{}' are never driven while other bits are", bitsText(gaps), name));
            }
        }

        if (isPlainVector(type) && width > 1) {
            std::unordered_map<const void*, Ranges> byProcess;
            for (const auto& d : drives) {
                if (d.kind == DriveKind::Clocked)
                    byProcess[d.process].emplace_back(d.lo, d.hi);
            }
            if (byProcess.size() >= 2 && std::all_of(byProcess.begin(), byProcess.end(), [&](const auto& p) {
                    return !uncovered(p.second, width).empty();
                })) {
                report("bus-split-across-blocks", path, name, symbol.location,
                       fmt::format("bits of '{}' are driven from {} separate sequential blocks; keep one register "
                                   "in one block",
                                   name, byProcess.size()));
            }
        }

        for (const auto* attr : compilation_.getAttributes(symbol)) {
            if (attr->name != "init")
                continue;
            const bool combDriver = std::any_of(drives.begin(), drives.end(), [](const DriveRec& d) {
                return d.kind != DriveKind::Clocked && d.kind != DriveKind::Other;
            });
            if (combDriver) {
                report("init-on-comb-net", path, name, attr->location,
                       fmt::format("'{}' has an init attribute but is driven combinationally; a power-up value "
                                   "only applies to flops",
                                   name));
            }
        }

        const auto& canonical = type.getCanonicalType();
        if (canonical.kind == SymbolKind::FixedSizeUnpackedArrayType && exactWidth && !drives.empty() &&
            !readRanges.empty()) {
            const auto& array = canonical.as<FixedSizeUnpackedArrayType>();
            const uint32_t elementWidth = bitstreamWidth(array.elementType);
            const auto range = array.range;
            // Constant fills such as '{default: '0} do not make an element live.
            Ranges driven;
            for (const auto& d : drives) {
                std::vector<Slice> sources;
                if (d.rhs)
                    collectAllRefs(*d.rhs, sources);
                if (!d.rhs || !sources.empty())
                    driven.emplace_back(d.lo, d.hi);
            }
            std::vector<int32_t> unread;
            for (uint32_t i = 0; i < range.width() && unread.size() < 64; ++i) {
                const uint32_t lo = i * elementWidth;
                const uint32_t hi = lo + elementWidth - 1;
                if (overlaps(driven, lo, hi) && !overlaps(readRanges, lo, hi))
                    unread.push_back(range.left > range.right ? range.right + int32_t(i) : range.right - int32_t(i));
            }
            if (!unread.empty()) {
                std::sort(unread.begin(), unread.end());
                std::string list;
                for (auto index : unread)
                    list += (list.empty() ? "" : ", ") + std::to_string(index);
                report("array-element-unread", path, name, symbol.location,
                       fmt::format("elements [{}] of array '{}' are written but never read", list, name));
            }
        }

        checkTristates(symbol, drives, dir, path);
    }

    void checkTristates(const ValueSymbol& symbol, const std::vector<DriveRec>& drives,
                        std::optional<ArgumentDirection> dir, const std::string& path) {
        const std::string name(symbol.name);
        std::vector<const DriveRec*> tristates;
        for (const auto& d : drives) {
            if (d.rhs && d.kind != DriveKind::Port && drivesHighZ(*d.rhs))
                tristates.push_back(&d);
        }
        if (tristates.empty())
            return;
        if (dir != ArgumentDirection::InOut) {
            report("tristate-in-core", path, name, tristates.front()->location,
                   fmt::format("'{}' is driven to 'z inside core logic; keep tristate buffers at the pads and use "
                               "a mux internally",
                               name));
        }
        for (size_t i = 0; i < tristates.size(); ++i) {
            for (size_t j = i + 1; j < tristates.size(); ++j) {
                const auto& a = *tristates[i];
                const auto& b = *tristates[j];
                if (a.kind != DriveKind::Continuous || b.kind != DriveKind::Continuous ||
                    std::max(a.lo, b.lo) > std::min(a.hi, b.hi))
                    continue;
                const auto ea = tristateEnable(*a.rhs);
                const auto eb = tristateEnable(*b.rhs);
                if (!ea || !eb)
                    continue;
                EnableModel model;
                if (!model.addLeaves(*ea->first) || !model.addLeaves(*eb->first) || !model.jointlyEnabled({*ea, *eb}))
                    continue;
                report("tristate-contention", path, name, b.location,
                       fmt::format("tristate drivers of '{}' have enables that are not mutually exclusive, so both "
                                   "can drive at once",
                                   name));
                return;
            }
        }
    }

    // ---- declarations ----

    void checkDeclaration(const ValueSymbol& symbol, const std::string& path) {
        const std::string name(symbol.name);
        if (!name.empty() && isVhdlReserved(name)) {
            report(
                "reserved-name", path, name, symbol.location,
                fmt::format("'{}' is a VHDL reserved word, which breaks mixed-language and VHDL netlist flows", name));
        }
        bool negative = false;
        bool unpackedDescending = false;
        for (const Type* type = &symbol.getType(); type;) {
            const auto& canonical = type->getCanonicalType();
            if (canonical.kind == SymbolKind::PackedArrayType) {
                const auto range = canonical.as<PackedArrayType>().range;
                negative |= range.left < 0 || range.right < 0;
                type = &canonical.as<PackedArrayType>().elementType;
            } else if (canonical.kind == SymbolKind::FixedSizeUnpackedArrayType) {
                const auto range = canonical.as<FixedSizeUnpackedArrayType>().range;
                negative |= range.left < 0 || range.right < 0;
                unpackedDescending |= range.left > range.right;
                type = &canonical.as<FixedSizeUnpackedArrayType>().elementType;
            } else {
                type = nullptr;
            }
        }
        if (negative) {
            report("negative-range", path, name, symbol.location,
                   fmt::format("'{}' is declared with a negative range bound, which misaligns bit indexing and "
                               "slicing",
                               name));
        }
        if (unpackedDescending) {
            report("unpacked-range-descending", path, name, symbol.location,
                   fmt::format("unpacked array '{}' is declared with a descending [hi:lo] range; element order "
                               "then differs from [0:N-1] in array copies, patterns, and $readmem",
                               name));
        }
    }
};

} // namespace

std::vector<Issue> collectStructuralLintIssues(slang::ast::Compilation& compilation, const std::string& top) {
    StructuralLinter linter(compilation);
    for (const auto* instance : compilation.getRoot().topInstances) {
        if (instance && (top.empty() || instance->name == top))
            linter.visitHierarchy(*instance);
    }
    linter.visitPackages();
    return linter.finish();
}

} // namespace connect
