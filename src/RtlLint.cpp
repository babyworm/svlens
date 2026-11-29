#include "RtlLint.h"

#include "ContinuousAssignment.h"

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/Expression.h>
#include <slang/ast/Statement.h>
#include <slang/ast/TimingControl.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/CallExpression.h>
#include <slang/ast/symbols/SubroutineSymbols.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/expressions/SelectExpressions.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/MiscStatements.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <slang/ast/types/AllTypes.h>

#include <fmt/core.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace connect {

namespace {

using namespace slang::ast;
using EK = ExpressionKind;

constexpr uint64_t kMaxCaseWidth = 16;

// Ordinal bits [lo, hi] (0 = LSB of the symbol's bitstream) of one symbol.
struct Slice {
    const ValueSymbol* sym = nullptr;
    uint32_t lo = 0;
    uint32_t hi = 0;
    uint32_t width() const { return hi - lo + 1; }
};

uint32_t bitstreamWidth(const Type& type) {
    if (type.isIntegral())
        return std::max<uint32_t>(type.getBitWidth(), 1);
    const auto width = type.isFixedSize() ? type.getBitstreamWidth() : 0;
    return width ? static_cast<uint32_t>(std::min<uint64_t>(width, 1u << 20)) : 1;
}

Slice wholeSlice(const ValueSymbol& symbol) {
    return {&symbol, 0, bitstreamWidth(symbol.getType()) - 1};
}

std::optional<int64_t> constantInt(const Expression& expr) {
    const auto* constant = expr.getConstant();
    if (!constant || !*constant || !constant->isInteger())
        return std::nullopt;
    return constant->integer().as<int64_t>();
}

// Resolves an lvalue/rvalue reference to the bits it names. Non-constant
// selections conservatively widen to the enclosing resolved slice.
std::optional<Slice> resolveSlice(const Expression& expr) {
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
        return wholeSlice(expr.as<ValueExpressionBase>().symbol);
    case EK::Conversion:
        return resolveSlice(expr.as<ConversionExpression>().operand());
    case EK::ElementSelect: {
        const auto& select = expr.as<ElementSelectExpression>();
        auto base = resolveSlice(select.value());
        const Type* valueType = select.value().type.get();
        if (!base || !valueType || !valueType->hasFixedRange() || !expr.type)
            return base;
        const auto index = constantInt(select.selector());
        const auto range = valueType->getFixedRange();
        if (!index || *index < range.lower() || *index > range.upper())
            return base;
        const uint64_t elementWidth = bitstreamWidth(*expr.type);
        const uint64_t offset = static_cast<uint64_t>(std::abs(*index - range.right)) * elementWidth;
        if (base->lo + offset + elementWidth - 1 > base->hi)
            return base;
        return Slice{base->sym, static_cast<uint32_t>(base->lo + offset),
                     static_cast<uint32_t>(base->lo + offset + elementWidth - 1)};
    }
    case EK::RangeSelect: {
        const auto& select = expr.as<RangeSelectExpression>();
        auto base = resolveSlice(select.value());
        const Type* valueType = select.value().type.get();
        if (!base || !valueType || !valueType->hasFixedRange() || !expr.type)
            return base;
        const auto* elementType = valueType->getArrayElementType();
        const uint64_t elementWidth = elementType ? bitstreamWidth(*elementType) : 1;
        const auto first = constantInt(select.left());
        const auto second = constantInt(select.right());
        if (!first || !second)
            return base;
        int64_t left = *first;
        int64_t right = *second;
        if (select.getSelectionKind() == RangeSelectionKind::IndexedUp) {
            right = left + *second - 1;
        } else if (select.getSelectionKind() == RangeSelectionKind::IndexedDown) {
            right = left - *second + 1;
        }
        const auto range = valueType->getFixedRange();
        if (std::min(left, right) < range.lower() || std::max(left, right) > range.upper())
            return base;
        const uint64_t a = static_cast<uint64_t>(std::abs(left - range.right));
        const uint64_t b = static_cast<uint64_t>(std::abs(right - range.right));
        const uint64_t lo = std::min(a, b) * elementWidth;
        const uint64_t hi = (std::max(a, b) + 1) * elementWidth - 1;
        if (base->lo + hi > base->hi)
            return base;
        return Slice{base->sym, static_cast<uint32_t>(base->lo + lo), static_cast<uint32_t>(base->lo + hi)};
    }
    case EK::MemberAccess: {
        const auto& access = expr.as<MemberAccessExpression>();
        auto base = resolveSlice(access.value());
        if (!base || !expr.type || access.member.kind != SymbolKind::Field || !access.value().type ||
            access.value().type->getCanonicalType().kind != SymbolKind::PackedStructType)
            return base;
        const uint64_t offset = access.member.as<FieldSymbol>().bitOffset;
        const uint64_t width = bitstreamWidth(*expr.type);
        if (base->lo + offset + width - 1 > base->hi)
            return base;
        return Slice{base->sym, static_cast<uint32_t>(base->lo + offset),
                     static_cast<uint32_t>(base->lo + offset + width - 1)};
    }
    default:
        return std::nullopt;
    }
}

bool isConstantExpr(const Expression& expr) {
    const auto* constant = expr.getConstant();
    return constant && *constant;
}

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

void collectSelectorRefs(const Expression& expr, std::vector<Slice>& refs);
void collectAllRefs(const Expression& expr, std::vector<Slice>& refs);

// Bits of each formal argument a subroutine body reads, so a call depends only
// on the argument fields the function uses. Owned by the active Linter.
struct SubroutineSummary {
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> reads; // per formal
    bool computing = false;
};
thread_local std::unordered_map<const SubroutineSymbol*, SubroutineSummary>* gSummaries = nullptr;

const SubroutineSummary* summaryOf(const SubroutineSymbol& subroutine) {
    if (!gSummaries)
        return nullptr;
    auto [entry, inserted] = gSummaries->try_emplace(&subroutine);
    if (!inserted)
        return entry->second.computing ? nullptr : &entry->second;
    entry->second.computing = true;
    // Follow data flow to the return value; reads that only feed unused
    // locals (e.g. `unused = ^arg;` lint sinks) do not make the result depend
    // on those argument bits.
    std::unordered_set<const ValueSymbol*> formals(subroutine.getArguments().begin(), subroutine.getArguments().end());
    std::unordered_map<const ValueSymbol*, std::vector<Slice>> deps;
    std::vector<Slice> controls;
    std::vector<Slice> refs; // bits reaching the return value
    auto expand = [&](const Expression& e) {
        std::vector<Slice> raw, out;
        collectAllRefs(e, raw);
        for (const auto& r : raw) {
            if (formals.contains(r.sym))
                out.push_back(r);
            else if (auto it = deps.find(r.sym); it != deps.end())
                out.insert(out.end(), it->second.begin(), it->second.end());
        }
        return out;
    };
    auto visitor = makeVisitor(
        [&](auto&, const ExpressionStatement& st) {
            if (st.expr.kind != EK::Assignment)
                return;
            const auto& assign = st.expr.as<AssignmentExpression>();
            auto in = expand(assign.right());
            if (assign.isCompound()) {
                auto self = expand(assign.left());
                in.insert(in.end(), self.begin(), self.end());
            }
            in.insert(in.end(), controls.begin(), controls.end());
            if (auto target = resolveSlice(assign.left())) {
                auto& list = deps[target->sym];
                list.insert(list.end(), in.begin(), in.end());
            }
        },
        [&](auto& self, const ConditionalStatement& st) {
            const auto mark = controls.size();
            for (const auto& condition : st.conditions) {
                auto c = expand(*condition.expr);
                controls.insert(controls.end(), c.begin(), c.end());
            }
            self.visitDefault(st);
            controls.resize(mark);
        },
        [&](auto& self, const CaseStatement& st) {
            const auto mark = controls.size();
            auto c = expand(st.expr);
            controls.insert(controls.end(), c.begin(), c.end());
            self.visitDefault(st);
            controls.resize(mark);
        },
        [&](auto&, const ReturnStatement& st) {
            if (!st.expr)
                return;
            auto r = expand(*st.expr);
            refs.insert(refs.end(), r.begin(), r.end());
            refs.insert(refs.end(), controls.begin(), controls.end());
        });
    subroutine.getBody().visit(visitor);
    if (subroutine.returnValVar) {
        if (auto it = deps.find(subroutine.returnValVar); it != deps.end())
            refs.insert(refs.end(), it->second.begin(), it->second.end());
    }
    for (const auto* formal : subroutine.getArguments()) {
        // Output/inout formals and task side effects: keep the argument.
        if (formal->direction != slang::ast::ArgumentDirection::In)
            refs.push_back(wholeSlice(*formal));
    }
    auto& summary = (*gSummaries)[&subroutine];
    for (const auto* formal : subroutine.getArguments()) {
        summary.reads.emplace_back();
        for (const auto& ref : refs) {
            if (ref.sym == formal)
                summary.reads.back().emplace_back(ref.lo, ref.hi);
        }
    }
    summary.computing = false;
    return &summary;
}

// All bits read by an expression; constant select chains keep their slice.
void collectAllRefs(const Expression& expr, std::vector<Slice>& refs) {
    auto selectChain = [&](auto& self, const auto& select) {
        if (auto slice = resolveSlice(select)) {
            refs.push_back(*slice);
            collectSelectorRefs(select, refs);
        } else {
            self.visitDefault(select);
        }
    };
    auto visitor =
        makeVisitor([&](auto&, const NamedValueExpression& named) { refs.push_back(wholeSlice(named.symbol)); },
                    [&](auto&, const HierarchicalValueExpression& hier) { refs.push_back(wholeSlice(hier.symbol)); },
                    [&](auto& self, const ElementSelectExpression& select) { selectChain(self, select); },
                    [&](auto& self, const RangeSelectExpression& select) { selectChain(self, select); },
                    [&](auto& self, const MemberAccessExpression& access) { selectChain(self, access); },
                    [&](auto& self, const CallExpression& call) {
                        const auto* const* subroutine = std::get_if<const SubroutineSymbol*>(&call.subroutine);
                        const auto* summary = subroutine && *subroutine ? summaryOf(**subroutine) : nullptr;
                        if (!summary) {
                            self.visitDefault(call);
                            return;
                        }
                        const auto args = call.arguments();
                        for (size_t i = 0; i < args.size(); ++i) {
                            if (!args[i])
                                continue;
                            const auto actual = resolveSlice(*args[i]);
                            if (!actual || i >= summary->reads.size()) {
                                collectAllRefs(*args[i], refs);
                                continue;
                            }
                            collectSelectorRefs(*args[i], refs);
                            for (const auto& [lo, hi] : summary->reads[i]) {
                                if (actual->lo + hi <= actual->hi)
                                    refs.push_back({actual->sym, actual->lo + lo, actual->lo + hi});
                                else
                                    refs.push_back(*actual);
                            }
                        }
                    });
    expr.visit(visitor);
}

void collectSelectorRefs(const Expression& expr, std::vector<Slice>& refs) {
    if (expr.kind == EK::ElementSelect) {
        const auto& select = expr.as<ElementSelectExpression>();
        if (!isConstantExpr(select.selector()))
            collectAllRefs(select.selector(), refs);
        collectSelectorRefs(select.value(), refs);
    } else if (expr.kind == EK::RangeSelect) {
        const auto& select = expr.as<RangeSelectExpression>();
        if (!isConstantExpr(select.left()))
            collectAllRefs(select.left(), refs);
        if (!isConstantExpr(select.right()))
            collectAllRefs(select.right(), refs);
        collectSelectorRefs(select.value(), refs);
    } else if (expr.kind == EK::MemberAccess) {
        collectSelectorRefs(expr.as<MemberAccessExpression>().value(), refs);
    } else if (expr.kind == EK::Conversion) {
        collectSelectorRefs(expr.as<ConversionExpression>().operand(), refs);
    }
}

void flattenSources(const Expression& expr, uint32_t offset, uint32_t resultWidth, bool positional,
                    std::vector<SourcePart>& out) {
    if (isConstantExpr(expr))
        return;
    const uint32_t width = expr.type ? bitstreamWidth(*expr.type) : resultWidth;
    auto addAll = [&](const Expression& e) {
        std::vector<Slice> refs;
        collectAllRefs(e, refs);
        for (const auto& ref : refs)
            out.push_back({ref, 0, resultWidth, false});
    };
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::ElementSelect:
    case EK::RangeSelect:
    case EK::MemberAccess: {
        if (auto slice = resolveSlice(expr)) {
            out.push_back({*slice, positional ? offset : 0, positional ? width : resultWidth, positional});
            std::vector<Slice> selectors;
            collectSelectorRefs(expr, selectors);
            for (const auto& ref : selectors)
                out.push_back({ref, 0, resultWidth, false});
            return;
        }
        addAll(expr);
        return;
    }
    case EK::Conversion:
        flattenSources(expr.as<ConversionExpression>().operand(), offset, resultWidth, positional, out);
        return;
    case EK::Concatenation: {
        uint32_t childOffset = offset;
        const auto operands = expr.as<ConcatenationExpression>().operands();
        for (size_t i = operands.size(); i > 0; --i) {
            const auto* operand = operands[i - 1];
            if (!operand || !operand->type)
                continue;
            flattenSources(*operand, childOffset, resultWidth, positional, out);
            childOffset += bitstreamWidth(*operand->type);
        }
        return;
    }
    case EK::SimpleAssignmentPattern:
    case EK::StructuredAssignmentPattern: {
        // Pattern elements occupy consecutive fields/elements, first is MSB.
        const auto elements = static_cast<const AssignmentPatternExpressionBase&>(expr).elements();
        uint32_t childOffset = offset;
        for (size_t i = elements.size(); i > 0; --i) {
            const auto* element = elements[i - 1];
            if (!element || !element->type)
                continue;
            flattenSources(*element, childOffset, resultWidth, positional, out);
            childOffset += bitstreamWidth(*element->type);
        }
        return;
    }
    case EK::UnaryOp: {
        const auto& unary = expr.as<UnaryExpression>();
        const bool bitwise = unary.op == UnaryOperator::BitwiseNot;
        flattenSources(unary.operand(), offset, resultWidth, positional && bitwise, out);
        return;
    }
    case EK::BinaryOp: {
        const auto& binary = expr.as<BinaryExpression>();
        const bool bitwise = binary.op == BinaryOperator::BinaryAnd || binary.op == BinaryOperator::BinaryOr ||
                             binary.op == BinaryOperator::BinaryXor || binary.op == BinaryOperator::BinaryXnor;
        flattenSources(binary.left(), offset, resultWidth, positional && bitwise, out);
        flattenSources(binary.right(), offset, resultWidth, positional && bitwise, out);
        return;
    }
    case EK::ConditionalOp: {
        const auto& conditional = expr.as<ConditionalExpression>();
        for (const auto& condition : conditional.conditions)
            flattenSources(*condition.expr, 0, resultWidth, false, out);
        flattenSources(conditional.left(), offset, resultWidth, positional, out);
        flattenSources(conditional.right(), offset, resultWidth, positional, out);
        return;
    }
    default:
        addAll(expr);
        return;
    }
}

void flattenTargets(const Expression& expr, uint32_t offset, std::vector<TargetPart>& out,
                    std::vector<Slice>& controls) {
    if (expr.kind == EK::Concatenation) {
        uint32_t childOffset = offset;
        const auto operands = expr.as<ConcatenationExpression>().operands();
        for (size_t i = operands.size(); i > 0; --i) {
            const auto* operand = operands[i - 1];
            if (!operand || !operand->type)
                continue;
            flattenTargets(*operand, childOffset, out, controls);
            childOffset += bitstreamWidth(*operand->type);
        }
        return;
    }
    if (auto slice = resolveSlice(expr)) {
        out.push_back({*slice, offset});
        collectSelectorRefs(expr, controls);
    }
}

bool isLocalVariable(const ValueSymbol& symbol) {
    const auto* scope = symbol.getParentScope();
    if (!scope)
        return false;
    const auto kind = scope->asSymbol().kind;
    return kind == SymbolKind::StatementBlock || kind == SymbolKind::Subroutine;
}

bool containsHighZ(const Expression& expr) {
    bool found = false;
    auto check = [&](const slang::SVInt& value) {
        for (uint32_t bit = 0; bit < value.getBitWidth() && !found; ++bit)
            found = value[static_cast<int32_t>(bit)].value == slang::logic_t::Z_VALUE;
    };
    auto visitor = makeVisitor([&](auto&, const IntegerLiteral& literal) { check(literal.getValue()); },
                               [&](auto&, const UnbasedUnsizedIntegerLiteral& literal) { check(literal.getValue()); });
    expr.visit(visitor);
    return found;
}

// One combinational or driving assignment: target bits read source bits.
struct Record {
    std::vector<TargetPart> targets;
    std::vector<SourcePart> sources;
    slang::SourceLocation location;
    std::string scope;
    size_t driver = 0; // distinct driving process / assignment / port
    bool combinational = false;
    bool tristate = false;
};

enum class BlockKind { Combinational, Clocked, Other };

BlockKind classify(const ProceduralBlockSymbol& block) {
    switch (block.procedureKind) {
    case ProceduralBlockKind::AlwaysComb:
        return BlockKind::Combinational;
    case ProceduralBlockKind::AlwaysFF:
        return BlockKind::Clocked;
    case ProceduralBlockKind::Always: {
        const auto& body = block.getBody();
        if (body.kind != StatementKind::Timed)
            return BlockKind::Other;
        const auto& timing = body.as<TimedStatement>().timing;
        auto hasEdge = [](const TimingControl& control) {
            if (control.kind == TimingControlKind::SignalEvent)
                return control.as<SignalEventControl>().edge != EdgeKind::None;
            if (control.kind == TimingControlKind::EventList) {
                for (const auto* event : control.as<EventListControl>().events) {
                    if (event && event->kind == TimingControlKind::SignalEvent &&
                        event->as<SignalEventControl>().edge != EdgeKind::None)
                        return true;
                }
            }
            return false;
        };
        if (timing.kind == TimingControlKind::ImplicitEvent)
            return BlockKind::Combinational;
        if (timing.kind == TimingControlKind::SignalEvent || timing.kind == TimingControlKind::EventList)
            return hasEdge(timing) ? BlockKind::Clocked : BlockKind::Combinational;
        return BlockKind::Other;
    }
    default:
        return BlockKind::Other;
    }
}

class Linter {
public:
    explicit Linter(const slang::SourceManager* sourceManager) : sourceManager_(sourceManager) {
        gSummaries = &summaries_;
    }
    ~Linter() { gSummaries = nullptr; }

    void visitInstance(const InstanceSymbol& instance, const std::string& path) { visitScope(instance.body, path); }

    std::vector<Issue> finish() {
        findCombLoops();
        findMultiDrivers();
        std::stable_sort(issues_.begin(), issues_.end(), [](const Issue& a, const Issue& b) {
            return std::tie(a.ruleId, a.port.instancePath, a.port.portName) <
                   std::tie(b.ruleId, b.port.instancePath, b.port.portName);
        });
        return std::move(issues_);
    }

private:
    const slang::SourceManager* sourceManager_;
    std::vector<Record> records_;
    std::vector<Issue> issues_;
    size_t nextDriver_ = 1;
    const ProceduralBlockSymbol* currentBlock_ = nullptr;
    std::unordered_map<const SubroutineSymbol*, SubroutineSummary> summaries_;
    std::set<std::tuple<std::string, std::string, uint64_t>> reported_;

    void report(const std::string& rule, const std::string& scope, const std::string& name,
                slang::SourceLocation location, std::string detail) {
        if (!reported_.emplace(rule, scope + "." + name, location.valid() ? location.offset() : 0).second)
            return;
        Issue issue;
        issue.type = Issue::Type::LINT;
        issue.severity = Issue::Severity::WARN;
        issue.ruleId = "svlens:" + rule;
        issue.port.instancePath = scope;
        issue.port.portName = name;
        issue.port.location = location;
        issue.detail = std::move(detail);
        issues_.push_back(std::move(issue));
    }

    void visitScope(const Scope& scope, const std::string& path) {
        for (const auto& member : scope.members()) {
            if (const auto* assignment = svlens::continuousAssignment(member)) {
                addAssignment(*assignment, {}, path, nextDriver_++, true);
                continue;
            }
            switch (member.kind) {
            case SymbolKind::ProceduralBlock:
                visitBlock(member.as<ProceduralBlockSymbol>(), path);
                break;
            case SymbolKind::Instance: {
                const auto& child = member.as<InstanceSymbol>();
                const std::string childPath = path + "." + std::string(child.name);
                visitPorts(child, path);
                visitInstance(child, childPath);
                break;
            }
            case SymbolKind::InstanceArray:
                for (const auto* element : member.as<InstanceArraySymbol>().elements) {
                    if (element && element->kind == SymbolKind::Instance) {
                        const auto& child = element->as<InstanceSymbol>();
                        visitPorts(child, path);
                        visitInstance(child, child.getHierarchicalPath());
                    }
                }
                break;
            case SymbolKind::GenerateBlock: {
                const auto& block = member.as<GenerateBlockSymbol>();
                if (!block.isUninstantiated)
                    visitScope(block, path + "." + std::string(block.name));
                break;
            }
            case SymbolKind::GenerateBlockArray: {
                const auto& array = member.as<GenerateBlockArraySymbol>();
                for (const auto* entry : array.entries) {
                    if (entry && !entry->isUninstantiated)
                        visitScope(*entry, path + "." + std::string(array.name) + "[" +
                                               (entry->arrayIndex ? entry->arrayIndex->toString()
                                                                  : std::to_string(entry->constructIndex)) +
                                               "]");
                }
                break;
            }
            default:
                break;
            }
        }
    }

    void visitPorts(const InstanceSymbol& child, const std::string& parentPath) {
        for (const auto* connection : child.getPortConnections()) {
            if (!connection || connection->port.kind != SymbolKind::Port)
                continue;
            const auto& port = connection->port.as<PortSymbol>();
            const auto* internal = port.internalSymbol;
            const auto* expr = connection->getExpression();
            if (!internal || !expr || !internal->isValue())
                continue;
            const auto& value = internal->as<ValueSymbol>();
            Record record;
            record.location = expr->sourceRange.start();
            record.scope = parentPath;
            record.driver = nextDriver_++;
            record.combinational = true;
            if (port.direction == slang::ast::ArgumentDirection::In) {
                const auto slice = wholeSlice(value);
                record.targets.push_back({slice, 0});
                flattenSources(*expr, 0, slice.width(), true, record.sources);
                record.tristate = containsHighZ(*expr);
            } else if (port.direction == slang::ast::ArgumentDirection::Out && expr->kind == EK::Assignment) {
                std::vector<Slice> controls;
                flattenTargets(expr->as<AssignmentExpression>().left(), 0, record.targets, controls);
                const auto slice = wholeSlice(value);
                record.sources.push_back({slice, 0, slice.width(), true});
            } else {
                continue;
            }
            records_.push_back(std::move(record));
        }
    }

    void addAssignment(const AssignmentExpression& assign, const std::vector<Slice>& controls, const std::string& path,
                       size_t driver, bool combinational,
                       const std::unordered_set<const ValueSymbol*>* assigned = nullptr) {
        Record record;
        record.location = assign.sourceRange.start();
        record.scope = path;
        record.driver = driver;
        record.combinational = combinational;
        std::vector<Slice> targetControls;
        flattenTargets(assign.left(), 0, record.targets, targetControls);
        const uint32_t width = assign.left().type ? bitstreamWidth(*assign.left().type) : 1;
        if (!assign.isLValueArg())
            flattenSources(assign.right(), 0, width, true, record.sources);
        if (assign.isCompound())
            flattenSources(assign.left(), 0, width, true, record.sources);
        for (const auto& control : controls)
            record.sources.push_back({control, 0, width, false});
        for (const auto& control : targetControls)
            record.sources.push_back({control, 0, width, false});
        if (assigned) {
            std::erase_if(record.sources, [&](const SourcePart& part) { return assigned->contains(part.src.sym); });
        }
        record.tristate = !assign.isLValueArg() && containsHighZ(assign.right());
        records_.push_back(std::move(record));
    }

    std::string nameOf(const ValueSymbol& symbol) const { return std::string(symbol.name); }

    void visitBlock(const ProceduralBlockSymbol& block, const std::string& path) {
        const auto kind = classify(block);
        if (block.procedureKind == ProceduralBlockKind::Initial || block.procedureKind == ProceduralBlockKind::Final)
            return;
        const size_t driver = nextDriver_++;
        std::unordered_set<const ValueSymbol*> assigned;
        currentBlock_ = &block;
        walk(block.getBody(), {}, path, driver, kind, assigned);
        currentBlock_ = nullptr;
    }

    void checkAssignmentStyle(const AssignmentExpression& assign, const std::string& path, BlockKind kind) {
        std::vector<TargetPart> targets;
        std::vector<Slice> unused;
        flattenTargets(assign.left(), 0, targets, unused);
        for (const auto& target : targets) {
            if (isLocalVariable(*target.dst.sym))
                continue;
            if (kind == BlockKind::Clocked && !assign.isNonBlocking())
                report("blocking-in-ff", path, nameOf(*target.dst.sym), assign.sourceRange.start(),
                       fmt::format("blocking assignment to '{}' in a clocked block; use '<=' to avoid a "
                                   "simulation/synthesis race",
                                   nameOf(*target.dst.sym)));
            if (kind == BlockKind::Combinational && assign.isNonBlocking())
                report("nonblocking-in-comb", path, nameOf(*target.dst.sym), assign.sourceRange.start(),
                       fmt::format("nonblocking assignment to '{}' in a combinational block; use '='",
                                   nameOf(*target.dst.sym)));
        }
    }

    void handleAssignment(const AssignmentExpression& assign, const std::vector<Slice>& controls,
                          const std::string& path, size_t driver, BlockKind kind,
                          std::unordered_set<const ValueSymbol*>& assigned) {
        checkAssignmentStyle(assign, path, kind);
        const bool combinational = kind == BlockKind::Combinational;
        addAssignment(assign, controls, path, driver, combinational, combinational ? &assigned : nullptr);
        std::vector<TargetPart> targets;
        std::vector<Slice> unused;
        flattenTargets(assign.left(), 0, targets, unused);
        for (const auto& target : targets)
            assigned.insert(target.dst.sym);
    }

    void walk(const Statement& stmt, std::vector<Slice> controls, const std::string& path, size_t driver,
              BlockKind kind, std::unordered_set<const ValueSymbol*>& assigned) {
        switch (stmt.kind) {
        case StatementKind::Block:
            walk(stmt.as<BlockStatement>().body, controls, path, driver, kind, assigned);
            return;
        case StatementKind::List:
            for (const auto* child : stmt.as<StatementList>().list) {
                if (child)
                    walk(*child, controls, path, driver, kind, assigned);
            }
            return;
        case StatementKind::Timed:
            walk(stmt.as<TimedStatement>().stmt, controls, path, driver, kind, assigned);
            return;
        case StatementKind::ExpressionStatement: {
            const auto& expr = stmt.as<ExpressionStatement>().expr;
            if (expr.kind == EK::Assignment)
                handleAssignment(expr.as<AssignmentExpression>(), controls, path, driver, kind, assigned);
            return;
        }
        case StatementKind::Conditional: {
            const auto& conditional = stmt.as<ConditionalStatement>();
            // A constant condition (e.g. a parameter) leaves the other branch
            // statically dead; slang does not fold constants inside it.
            if (conditional.conditions.size() == 1 && !conditional.conditions.front().pattern) {
                if (const auto* value = conditional.conditions.front().expr->getConstant(); value && *value) {
                    if (value->isTrue())
                        walk(conditional.ifTrue, controls, path, driver, kind, assigned);
                    else if (conditional.ifFalse)
                        walk(*conditional.ifFalse, controls, path, driver, kind, assigned);
                    return;
                }
            }
            auto inner = controls;
            for (const auto& condition : conditional.conditions)
                collectAllRefs(*condition.expr, inner);
            filterAssigned(inner, assigned);
            auto trueSet = assigned;
            walk(conditional.ifTrue, inner, path, driver, kind, trueSet);
            auto falseSet = assigned;
            if (conditional.ifFalse)
                walk(*conditional.ifFalse, inner, path, driver, kind, falseSet);
            assigned.insert(trueSet.begin(), trueSet.end());
            assigned.insert(falseSet.begin(), falseSet.end());
            return;
        }
        case StatementKind::Case: {
            const auto& caseStmt = stmt.as<CaseStatement>();
            if (currentBlock_ && caseStmt.condition != CaseStatementCondition::Inside) {
                if (const auto* selector = caseStmt.expr.getConstant(); selector && *selector) {
                    EvalContext context(*currentBlock_);
                    const auto [branch, known] = caseStmt.getKnownBranch(context);
                    if (known) {
                        if (branch)
                            walk(*branch, controls, path, driver, kind, assigned);
                        return;
                    }
                }
            }
            checkCaseCoverage(caseStmt, path);
            auto inner = controls;
            collectAllRefs(caseStmt.expr, inner);
            for (const auto& item : caseStmt.items) {
                for (const auto* itemExpr : item.expressions)
                    collectAllRefs(*itemExpr, inner);
            }
            filterAssigned(inner, assigned);
            auto merged = assigned;
            for (const auto& item : caseStmt.items) {
                auto branch = assigned;
                if (item.stmt)
                    walk(*item.stmt, inner, path, driver, kind, branch);
                merged.insert(branch.begin(), branch.end());
            }
            if (caseStmt.defaultCase) {
                auto branch = assigned;
                walk(*caseStmt.defaultCase, inner, path, driver, kind, branch);
                merged.insert(branch.begin(), branch.end());
            }
            assigned = std::move(merged);
            return;
        }
        default: {
            // Loops and other statements: visit nested assignments and cases in order.
            auto visitor = makeVisitor(
                [&](auto&, const AssignmentExpression& assign) {
                    handleAssignment(assign, controls, path, driver, kind, assigned);
                },
                [&](auto& self, const CaseStatement& caseStmt) {
                    checkCaseCoverage(caseStmt, path);
                    self.visitDefault(caseStmt);
                });
            stmt.visit(visitor);
            return;
        }
        }
    }

    static void filterAssigned(std::vector<Slice>& refs, const std::unordered_set<const ValueSymbol*>& assigned) {
        std::erase_if(refs, [&](const Slice& slice) { return assigned.contains(slice.sym); });
    }

    void checkCaseCoverage(const CaseStatement& caseStmt, const std::string& path) {
        if (caseStmt.defaultCase || !caseStmt.expr.type || !caseStmt.expr.type->isIntegral())
            return;
        if (caseStmt.condition == CaseStatementCondition::Inside)
            return;
        const auto& selectorType = caseStmt.expr.type->getCanonicalType();
        if (selectorType.kind == SymbolKind::EnumType)
            return; // slang reports incomplete enum cases itself
        const uint64_t width = caseStmt.expr.type->getBitWidth();
        if (width == 0 || width > kMaxCaseWidth)
            return;
        struct Pattern {
            uint64_t value;
            uint64_t care;
        };
        std::vector<Pattern> patterns;
        for (const auto& item : caseStmt.items) {
            for (const auto* itemExpr : item.expressions) {
                const auto* constant = itemExpr->getConstant();
                if (!constant || !*constant || !constant->isInteger())
                    return;
                const auto& value = constant->integer();
                Pattern pattern{0, 0};
                for (uint32_t bit = 0; bit < width; ++bit) {
                    const auto logic =
                        bit < value.getBitWidth() ? value[static_cast<int32_t>(bit)] : slang::logic_t(false);
                    const bool wildcardZ =
                        logic.value == slang::logic_t::Z_VALUE && caseStmt.condition != CaseStatementCondition::Normal;
                    const bool wildcardX = logic.value == slang::logic_t::X_VALUE &&
                                           caseStmt.condition == CaseStatementCondition::WildcardXOrZ;
                    if (wildcardZ || wildcardX)
                        continue;
                    if (logic.isUnknown())
                        return; // X/Z item in a plain case never matches binary values
                    pattern.care |= uint64_t{1} << bit;
                    if (logic.value == 1)
                        pattern.value |= uint64_t{1} << bit;
                }
                patterns.push_back(pattern);
            }
        }
        const uint64_t count = uint64_t{1} << width;
        for (uint64_t candidate = 0; candidate < count; ++candidate) {
            const bool covered = std::any_of(patterns.begin(), patterns.end(),
                                             [&](const Pattern& p) { return (candidate & p.care) == p.value; });
            if (!covered) {
                report("case-incomplete", path, "case", caseStmt.sourceRange.start(),
                       fmt::format("case without default does not cover all {}-bit selector values (e.g. "
                                   "{}'h{:x}); unlisted values keep stale state or infer a latch",
                                   width, width, candidate));
                return;
            }
        }
    }

    // ---- combinational loops -------------------------------------------------

    void findCombLoops() {
        // Stage 1: symbol-level strongly connected components.
        std::unordered_map<const ValueSymbol*, uint32_t> ids;
        std::vector<const ValueSymbol*> symbols;
        auto idOf = [&](const ValueSymbol* symbol) {
            auto [it, inserted] = ids.try_emplace(symbol, static_cast<uint32_t>(symbols.size()));
            if (inserted)
                symbols.push_back(symbol);
            return it->second;
        };
        std::vector<std::vector<uint32_t>> edges;
        std::vector<bool> selfEdge;
        for (const auto& record : records_) {
            if (!record.combinational)
                continue;
            for (const auto& target : record.targets) {
                const auto to = idOf(target.dst.sym);
                for (const auto& source : record.sources) {
                    const auto from = idOf(source.src.sym);
                    if (edges.size() < symbols.size()) {
                        edges.resize(symbols.size());
                        selfEdge.resize(symbols.size(), false);
                    }
                    edges[from].push_back(to);
                    if (from == to)
                        selfEdge[to] = true;
                }
            }
        }
        edges.resize(symbols.size());
        selfEdge.resize(symbols.size(), false);
        const auto components = tarjan(edges);
        for (const auto& component : components) {
            if (component.size() == 1 && !selfEdge[component.front()])
                continue;
            std::unordered_set<const ValueSymbol*> members;
            for (const auto id : component)
                members.insert(symbols[id]);
            confirmBitLoop(members);
        }
    }

    static std::vector<std::vector<uint32_t>> tarjan(const std::vector<std::vector<uint32_t>>& edges) {
        const uint32_t n = static_cast<uint32_t>(edges.size());
        constexpr uint32_t kUnvisited = UINT32_MAX;
        std::vector<uint32_t> index(n, kUnvisited), low(n, 0);
        std::vector<bool> onStack(n, false);
        std::vector<uint32_t> stack;
        std::vector<std::vector<uint32_t>> components;
        uint32_t counter = 0;
        struct Frame {
            uint32_t node;
            size_t next;
        };
        for (uint32_t start = 0; start < n; ++start) {
            if (index[start] != kUnvisited)
                continue;
            std::vector<Frame> frames{{start, 0}};
            index[start] = low[start] = counter++;
            stack.push_back(start);
            onStack[start] = true;
            while (!frames.empty()) {
                auto& frame = frames.back();
                if (frame.next < edges[frame.node].size()) {
                    const auto next = edges[frame.node][frame.next++];
                    if (index[next] == kUnvisited) {
                        index[next] = low[next] = counter++;
                        stack.push_back(next);
                        onStack[next] = true;
                        frames.push_back({next, 0});
                    } else if (onStack[next]) {
                        low[frame.node] = std::min(low[frame.node], index[next]);
                    }
                    continue;
                }
                const auto node = frame.node;
                frames.pop_back();
                if (!frames.empty())
                    low[frames.back().node] = std::min(low[frames.back().node], low[node]);
                if (low[node] == index[node]) {
                    std::vector<uint32_t> component;
                    uint32_t member;
                    do {
                        member = stack.back();
                        stack.pop_back();
                        onStack[member] = false;
                        component.push_back(member);
                    } while (member != node);
                    components.push_back(std::move(component));
                }
            }
        }
        return components;
    }

    // Stage 2: rebuild the component at bit level so disjoint slices of one
    // vector (carry chains, shift registers in comb logic) are not loops.
    void confirmBitLoop(const std::unordered_set<const ValueSymbol*>& members) {
        std::unordered_map<const ValueSymbol*, uint32_t> base;
        uint32_t nodes = 0;
        for (const auto* symbol : members) {
            base[symbol] = nodes;
            nodes += bitstreamWidth(symbol->getType());
        }
        std::vector<std::vector<uint32_t>> edges(nodes);
        std::vector<const Record*> owner;
        auto bit = [&](const Slice& slice, uint32_t offset) { return base[slice.sym] + slice.lo + offset; };
        auto addNode = [&]() {
            edges.emplace_back();
            return static_cast<uint32_t>(edges.size() - 1);
        };
        std::vector<const Record*> loopRecords;
        for (const auto& record : records_) {
            if (!record.combinational)
                continue;
            for (const auto& target : record.targets) {
                if (!members.contains(target.dst.sym))
                    continue;
                for (const auto& source : record.sources) {
                    if (!members.contains(source.src.sym))
                        continue;
                    loopRecords.push_back(&record);
                    const uint32_t targetBegin = target.offset;
                    const uint32_t targetEnd = target.offset + target.dst.width();
                    if (source.positional) {
                        const uint32_t begin = std::max(targetBegin, source.offset);
                        const uint32_t end =
                            std::min({targetEnd, source.offset + source.width, source.offset + source.src.width()});
                        for (uint32_t r = begin; r < end; ++r)
                            edges[bit(source.src, r - source.offset)].push_back(bit(target.dst, r - targetBegin));
                    } else {
                        const auto hub = addNode();
                        for (uint32_t s = 0; s < source.src.width(); ++s)
                            edges[bit(source.src, s)].push_back(hub);
                        for (uint32_t t = 0; t < target.dst.width(); ++t)
                            edges[hub].push_back(bit(target.dst, t));
                    }
                }
            }
        }
        const auto components = tarjan(edges);
        for (const auto& component : components) {
            bool loop = component.size() > 1;
            if (!loop) {
                const auto node = component.front();
                loop = std::find(edges[node].begin(), edges[node].end(), node) != edges[node].end();
            }
            if (!loop)
                continue;
            std::set<std::string> names;
            for (const auto node : component) {
                if (node >= nodes)
                    continue;
                for (const auto& [symbol, start] : base) {
                    // A loop only through block-local temporaries (loop counters)
                    // is not hardware feedback.
                    if (node >= start && node < start + bitstreamWidth(symbol->getType()) && !isLocalVariable(*symbol))
                        names.insert(std::string(symbol->name));
                }
            }
            if (names.empty() || loopRecords.empty())
                continue;
            std::string list;
            for (const auto& name : names)
                list += (list.empty() ? "" : ", ") + name;
            const auto* first = loopRecords.front();
            report("comb-loop", first->scope, *names.begin(), first->location,
                   fmt::format("combinational loop through {} (no register breaks the feedback)", list));
            return;
        }
    }

    // ---- multiple drivers ----------------------------------------------------

    void findMultiDrivers() {
        struct Drive {
            uint32_t lo, hi;
            size_t driver;
            bool tristate;
            slang::SourceLocation location;
            std::string scope;
        };
        std::map<const ValueSymbol*, std::vector<Drive>> drives;
        for (const auto& record : records_) {
            for (const auto& target : record.targets)
                drives[target.dst.sym].push_back(
                    {target.dst.lo, target.dst.hi, record.driver, record.tristate, record.location, record.scope});
        }
        for (auto& [symbol, list] : drives) {
            if (symbol->kind == SymbolKind::Net) {
                const auto netKind = symbol->as<NetSymbol>().netType.netKind;
                if (netKind != NetType::Wire && netKind != NetType::UWire)
                    continue;
            }
            bool done = false;
            for (size_t i = 0; i < list.size() && !done; ++i) {
                for (size_t j = i + 1; j < list.size() && !done; ++j) {
                    const auto& a = list[i];
                    const auto& b = list[j];
                    if (a.driver == b.driver || a.tristate || b.tristate)
                        continue;
                    if (std::max(a.lo, b.lo) > std::min(a.hi, b.hi))
                        continue;
                    report("multi-driven", b.scope, std::string(symbol->name), b.location,
                           fmt::format("'{}' bits [{}:{}] are driven by more than one process, assignment, or "
                                       "output port",
                                       std::string(symbol->name), std::min(a.hi, b.hi), std::max(a.lo, b.lo)));
                    done = true;
                }
            }
        }
    }
};

} // namespace

std::vector<Issue> collectRtlLintIssues(slang::ast::Compilation& compilation, const std::string& top) {
    Linter linter(compilation.getSourceManager());
    for (const auto* instance : compilation.getRoot().topInstances) {
        if (instance && (top.empty() || instance->name == top))
            linter.visitInstance(*instance, std::string(instance->name));
    }
    return linter.finish();
}

} // namespace connect
