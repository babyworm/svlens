// Clock and reset structure rules (no SDC needed).
//
// The design is flattened into a bit-level driver table: continuous assigns,
// port connections, combinational and latch processes, and a flop table built
// from every edge-triggered process (clock, async controls with polarity, the
// first synchronous condition, reset branches, D-input records). Clock and
// reset pins are traced through buffers, inverters, ports, and DFT muxes to a
// root (primary input, flop, latch, or combinational logic); the rules below
// compare those roots.

#include "lint/LintRules.h"

#include "ContinuousAssignment.h"
#include "RtlLintUtil.h"

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/Expression.h>
#include <slang/ast/Statement.h>
#include <slang/ast/TimingControl.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/expressions/SelectExpressions.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/LoopStatements.h>
#include <slang/ast/statements/MiscStatements.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>

#include <fmt/core.h>

#include <algorithm>
#include <cctype>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace connect {

namespace {

using namespace slang::ast;
using namespace lintutil;
using EK = ExpressionKind;

constexpr int kMaxTraceDepth = 96;
constexpr size_t kMaxConeSteps = 128;
constexpr size_t kMaxLeafBits = 64;

struct Bit {
    const ValueSymbol* sym = nullptr;
    uint32_t bit = 0;
    bool operator==(const Bit& o) const { return sym == o.sym && bit == o.bit; }
};

struct BitHash {
    size_t operator()(const Bit& b) const { return std::hash<const void*>()(b.sym) * 31 + b.bit; }
};

// Continuous drivers are classified by the shape of their right-hand side.
enum class RecKind { Wire, Invert, Mux, Logic, Latch, FlopD, FlopR };

struct Rec {
    RecKind kind = RecKind::Logic;
    std::vector<TargetPart> targets;
    std::vector<SourcePart> sources;                   // data
    std::vector<SourcePart> controls;                  // enclosing conditions (procedural)
    std::vector<SourcePart> armTrue, armFalse, select; // Mux only
    const Expression* rhs = nullptr;
    int flop = -1;
    slang::SourceLocation loc;
    std::string scope;
};

struct AsyncCtl {
    Slice sig;
    bool activeLow = false;
    slang::SourceLocation loc;
};

struct SyncCtl {
    Slice sig;
    bool activeLow = false;
    slang::SourceLocation loc;
};

struct Flop {
    const ProceduralBlockSymbol* block = nullptr;
    std::string scope;
    slang::SourceLocation loc;
    Slice clock;
    EdgeKind edge = EdgeKind::PosEdge;
    std::vector<AsyncCtl> asyncs;
    std::optional<SyncCtl> sync;
    std::vector<size_t> recs; // FlopD records
    std::set<const ValueSymbol*> funcTargets;
};

enum class RootKind { PI, Flop, Latch, Logic, Const, Undriven, Unknown };

struct Root {
    RootKind kind = RootKind::Unknown;
    Bit node;         // PI / Flop / Latch / Undriven
    size_t rec = 0;   // Logic
    uint32_t bit = 0; // Logic result bit
    int flop = -1;
    bool inverted = false;
    bool modeDependent = false; // followed a functional arm of a runtime test mux
};

struct Key {
    const void* p = nullptr;
    uint32_t a = 0;
    bool operator==(const Key& o) const { return p == o.p && a == o.a; }
    bool operator<(const Key& o) const { return std::tie(p, a) < std::tie(o.p, o.a); }
};

struct KeyHash {
    size_t operator()(const Key& k) const { return std::hash<const void*>()(k.p) * 31 + k.a; }
};

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// Identifier words split on non-alphanumerics and camelCase humps:
// "scan_mode_i" -> scan, mode, i; "sysRstN" -> sys, rst, n.
std::vector<std::string> nameWords(std::string_view name) {
    std::vector<std::string> words(1);
    char prev = 0;
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (!std::isalnum(u)) {
            if (!words.back().empty())
                words.emplace_back();
        } else {
            if (std::isupper(u) && std::islower(static_cast<unsigned char>(prev)) && !words.back().empty())
                words.emplace_back();
            words.back() += static_cast<char>(std::tolower(u));
        }
        prev = c;
    }
    if (words.back().empty())
        words.pop_back();
    return words;
}

// Word-based so that functional names ("latest", "attest") do not match.
bool isDftName(std::string_view name) {
    for (const auto& w : nameWords(name)) {
        if (w.starts_with("scan") || w.starts_with("test") || w.starts_with("dft") || w == "tst")
            return true;
    }
    return false;
}

// A word starting with rst/reset, optionally after a one-letter qualifier
// (srst, arst, presetn); "burst" and "first" do not match.
bool isResetName(std::string_view name) {
    auto resetWord = [](std::string_view w) { return w.starts_with("rst") || w.starts_with("reset"); };
    for (const auto& w : nameWords(name)) {
        if (resetWord(w) || (w.size() > 1 && resetWord(std::string_view(w).substr(1))))
            return true;
    }
    return false;
}

bool isClockName(std::string_view name) {
    const auto n = lower(name);
    return n.find("clk") != std::string::npos || n.find("clock") != std::string::npos;
}

const Expression& stripConversions(const Expression& expr) {
    const Expression* e = &expr;
    while (e->kind == EK::Conversion)
        e = &e->as<ConversionExpression>().operand();
    return *e;
}

bool isWiring(const Expression& expr) {
    const auto& e = stripConversions(expr);
    switch (e.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
        return true;
    case EK::ElementSelect: {
        const auto& s = e.as<ElementSelectExpression>();
        return isConstantExpr(s.selector()) && isWiring(s.value());
    }
    case EK::RangeSelect: {
        const auto& s = e.as<RangeSelectExpression>();
        return isConstantExpr(s.left()) && isConstantExpr(s.right()) && isWiring(s.value());
    }
    case EK::MemberAccess:
        return isWiring(e.as<MemberAccessExpression>().value());
    case EK::Concatenation:
        for (const auto* operand : e.as<ConcatenationExpression>().operands()) {
            if (operand && !isWiring(*operand))
                return false;
        }
        return true;
    default:
        return isConstantExpr(e) || e.kind == EK::IntegerLiteral || e.kind == EK::UnbasedUnsizedIntegerLiteral;
    }
}

RecKind classifyRhs(const Expression& rhs) {
    const auto& e = stripConversions(rhs);
    if (isWiring(e))
        return RecKind::Wire;
    if (e.kind == EK::UnaryOp) {
        const auto& u = e.as<UnaryExpression>();
        if ((u.op == UnaryOperator::BitwiseNot || u.op == UnaryOperator::LogicalNot) && isWiring(u.operand()))
            return RecKind::Invert;
    }
    if (e.kind == EK::ConditionalOp) {
        const auto& c = e.as<ConditionalExpression>();
        if (c.conditions.size() == 1 && !c.conditions[0].pattern)
            return RecKind::Mux;
    }
    return RecKind::Logic;
}

// True for references that are not elaboration-time constants.
bool readsSignal(const Expression& expr) {
    if (isConstantExpr(expr))
        return false;
    std::vector<Slice> refs;
    collectAllRefs(expr, refs);
    for (const auto& ref : refs) {
        const auto kind = ref.sym->kind;
        if ((kind == SymbolKind::Variable || kind == SymbolKind::Net || kind == SymbolKind::ModportPort) &&
            !isLocalVariable(*ref.sym))
            return true;
    }
    return false;
}

// Integer value of a comparison constant, including unbased `'0` / `'1`.
std::optional<int64_t> testConstant(const Expression& expr) {
    if (auto value = constantInt(expr))
        return value;
    const auto& e = stripConversions(expr);
    if (e.kind == EK::UnbasedUnsizedIntegerLiteral) {
        const auto value = e.as<UnbasedUnsizedIntegerLiteral>().getValue();
        if (!value.hasUnknown())
            return value.isOdd() ? 1 : 0;
    }
    return constantInt(e);
}

// `x`, `!x`, `~x`, `x == 0`, `x != 1'b0`, `x === '0`, ... on a 1-bit reference.
std::optional<std::pair<Slice, bool>> matchTest(const Expression& cond) {
    const auto& e = stripConversions(cond);
    if (e.kind == EK::UnaryOp) {
        const auto& u = e.as<UnaryExpression>();
        if (u.op == UnaryOperator::LogicalNot || u.op == UnaryOperator::BitwiseNot) {
            auto inner = matchTest(u.operand());
            if (inner)
                inner->second = !inner->second;
            return inner;
        }
        return std::nullopt;
    }
    if (e.kind == EK::BinaryOp) {
        const auto& b = e.as<BinaryExpression>();
        const bool eq = b.op == BinaryOperator::Equality || b.op == BinaryOperator::CaseEquality;
        const bool ne = b.op == BinaryOperator::Inequality || b.op == BinaryOperator::CaseInequality;
        if (!eq && !ne)
            return std::nullopt;
        const Expression* sig = &b.left();
        auto value = testConstant(b.right());
        if (!value) {
            sig = &b.right();
            value = testConstant(b.left());
        }
        if (!value || (*value != 0 && *value != 1))
            return std::nullopt;
        auto inner = matchTest(*sig);
        if (inner && (*value == 0) == eq)
            inner->second = !inner->second;
        return inner;
    }
    if (!isWiring(e) || isConstantExpr(e))
        return std::nullopt;
    auto slice = resolveSlice(e);
    if (!slice || slice->width() != 1)
        return std::nullopt;
    return std::make_pair(*slice, false); // active high
}

// A disjunction of 1-bit tests (`!a || !b`, `~(a & b)`): every term is one
// reset assertion that enters the same branch.
bool matchTests(const Expression& cond, bool negate, std::vector<std::pair<Slice, bool>>& out) {
    const auto& e = stripConversions(cond);
    if (e.kind == EK::UnaryOp) {
        const auto& u = e.as<UnaryExpression>();
        if (u.op == UnaryOperator::LogicalNot || u.op == UnaryOperator::BitwiseNot)
            return matchTests(u.operand(), !negate, out);
    } else if (e.kind == EK::BinaryOp) {
        const auto& b = e.as<BinaryExpression>();
        const bool orOp = b.op == BinaryOperator::LogicalOr || b.op == BinaryOperator::BinaryOr;
        const bool andOp = b.op == BinaryOperator::LogicalAnd || b.op == BinaryOperator::BinaryAnd;
        if ((orOp && !negate) || (andOp && negate))
            return matchTests(b.left(), negate, out) && matchTests(b.right(), negate, out);
    }
    auto test = matchTest(e);
    if (!test)
        return false;
    if (negate)
        test->second = !test->second;
    out.push_back(*test);
    return true;
}

const Statement* unwrap(const Statement* stmt) {
    while (stmt) {
        if (stmt->kind == StatementKind::Block) {
            stmt = &stmt->as<BlockStatement>().body;
        } else if (stmt->kind == StatementKind::List) {
            const Statement* only = nullptr;
            size_t count = 0;
            for (const auto* child : stmt->as<StatementList>().list) {
                if (child && child->kind != StatementKind::Empty && child->kind != StatementKind::VariableDeclaration) {
                    only = child;
                    ++count;
                }
            }
            if (count != 1)
                return stmt;
            stmt = only;
        } else {
            return stmt;
        }
    }
    return stmt;
}

using AssignFn = std::function<void(const AssignmentExpression&, const std::vector<Slice>&)>;

void collectAssigns(const Statement& stmt, const std::vector<Slice>& controls, const AssignFn& fn) {
    switch (stmt.kind) {
    case StatementKind::Block:
        collectAssigns(stmt.as<BlockStatement>().body, controls, fn);
        return;
    case StatementKind::List:
        for (const auto* child : stmt.as<StatementList>().list) {
            if (child)
                collectAssigns(*child, controls, fn);
        }
        return;
    case StatementKind::Timed:
        collectAssigns(stmt.as<TimedStatement>().stmt, controls, fn);
        return;
    case StatementKind::ExpressionStatement: {
        const auto& expr = stmt.as<ExpressionStatement>().expr;
        if (expr.kind == EK::Assignment)
            fn(expr.as<AssignmentExpression>(), controls);
        return;
    }
    case StatementKind::Conditional: {
        const auto& c = stmt.as<ConditionalStatement>();
        if (c.conditions.size() == 1 && !c.conditions[0].pattern) {
            if (const auto* value = c.conditions[0].expr->getConstant(); value && *value) {
                if (value->isTrue())
                    collectAssigns(c.ifTrue, controls, fn);
                else if (c.ifFalse)
                    collectAssigns(*c.ifFalse, controls, fn);
                return;
            }
        }
        auto inner = controls;
        for (const auto& condition : c.conditions)
            collectAllRefs(*condition.expr, inner);
        collectAssigns(c.ifTrue, inner, fn);
        if (c.ifFalse)
            collectAssigns(*c.ifFalse, inner, fn);
        return;
    }
    case StatementKind::Case: {
        const auto& c = stmt.as<CaseStatement>();
        auto inner = controls;
        collectAllRefs(c.expr, inner);
        for (const auto& item : c.items) {
            for (const auto* e : item.expressions)
                collectAllRefs(*e, inner);
        }
        for (const auto& item : c.items) {
            if (item.stmt)
                collectAssigns(*item.stmt, inner, fn);
        }
        if (c.defaultCase)
            collectAssigns(*c.defaultCase, inner, fn);
        return;
    }
    case StatementKind::ForLoop:
        collectAssigns(stmt.as<ForLoopStatement>().body, controls, fn);
        return;
    case StatementKind::ForeachLoop:
        collectAssigns(stmt.as<ForeachLoopStatement>().body, controls, fn);
        return;
    case StatementKind::RepeatLoop:
        collectAssigns(stmt.as<RepeatLoopStatement>().body, controls, fn);
        return;
    case StatementKind::WhileLoop:
        collectAssigns(stmt.as<WhileLoopStatement>().body, controls, fn);
        return;
    case StatementKind::DoWhileLoop:
        collectAssigns(stmt.as<DoWhileLoopStatement>().body, controls, fn);
        return;
    default:
        return;
    }
}

struct Event {
    Slice sig;
    EdgeKind edge;
    bool matched = false;
    const Expression* iff = nullptr;
};

// A modport member names the interface signal behind it.
const ValueSymbol* canon(const ValueSymbol* sym) {
    for (int guard = 0; sym && sym->kind == SymbolKind::ModportPort && guard < 8; ++guard) {
        const auto* internal = sym->as<ModportPortSymbol>().internalSymbol;
        if (!internal || !internal->isValue())
            break;
        sym = &internal->as<ValueSymbol>();
    }
    return sym;
}

Slice canon(Slice s) {
    s.sym = canon(s.sym);
    return s;
}

void canonTargets(std::vector<TargetPart>& targets) {
    for (auto& t : targets)
        t.dst.sym = canon(t.dst.sym);
}

void canonParts(std::vector<SourcePart>& parts) {
    for (auto& p : parts)
        p.src.sym = canon(p.src.sym);
}

// Marks the bits of `s` in a per-symbol bit map; very wide values (memories)
// are tracked as one unit.
void markBits(std::vector<bool>& bits, const Slice& s) {
    constexpr uint32_t kMaxTrackedBits = 4096;
    const uint32_t width = bitstreamWidth(s.sym->getType());
    if (width > kMaxTrackedBits) {
        bits.assign(1, true);
        return;
    }
    if (bits.size() < width)
        bits.resize(width, false);
    for (uint32_t k = s.lo; k <= s.hi && k < width; ++k)
        bits[k] = true;
}

class ResetClockLinter {
public:
    std::vector<Issue> run(const InstanceSymbol& top) {
        const std::string path(top.name);
        for (const auto* port : top.body.getPortList()) {
            if (port && port->kind == SymbolKind::Port) {
                const auto& p = port->as<PortSymbol>();
                if (!p.internalSymbol || !p.internalSymbol->isValue())
                    continue;
                portSyms_.insert(&p.internalSymbol->as<ValueSymbol>());
                if (p.direction == ArgumentDirection::In)
                    primaryInputs_.insert(&p.internalSymbol->as<ValueSymbol>());
                else if (p.direction == ArgumentDirection::Out)
                    primaryOutputs_.insert(&p.internalSymbol->as<ValueSymbol>());
            }
        }
        visitScope(top.body, path);
        analyze();
        return std::move(issues_);
    }

private:
    std::deque<Rec> recs_;
    std::vector<Flop> flops_;
    std::unordered_map<const ValueSymbol*, std::vector<std::pair<size_t, size_t>>> drivers_;
    std::unordered_set<const ValueSymbol*> primaryInputs_;
    std::unordered_set<const ValueSymbol*> primaryOutputs_;
    std::unordered_set<const ValueSymbol*> portSyms_;
    std::vector<std::pair<const ValueSymbol*, std::string>> initialized_;
    std::unordered_map<const ValueSymbol*, std::string> symScope_;
    std::vector<Issue> issues_;
    std::set<std::pair<std::string, std::string>> reported_;
    svlens::ContinuousAssignmentCache continuous_;
    SummaryScope summaries_;

    // ---- reporting ---------------------------------------------------------

    void report(const std::string& rule, const std::string& key, const std::string& scope, const std::string& name,
                slang::SourceLocation loc, std::string detail) {
        if (!reported_.emplace(rule, key).second)
            return;
        issues_.push_back(makeLintIssue(rule, scope, name, loc, std::move(detail)));
    }

    std::string bitName(const Bit& b) const {
        std::string name(b.sym->name);
        if (bitstreamWidth(b.sym->getType()) > 1)
            name += "[" + std::to_string(b.bit) + "]";
        return name;
    }

    std::string fullName(const Bit& b) const {
        auto it = symScope_.find(b.sym);
        return (it != symScope_.end() ? it->second + "." : std::string()) + bitName(b);
    }

    std::string keyString(const Key& k) const { return fmt::format("{}:{}", k.p, k.a); }

    // ---- netlist construction ---------------------------------------------

    size_t addRec(Rec rec) {
        canonTargets(rec.targets);
        for (auto* parts : {&rec.sources, &rec.controls, &rec.armTrue, &rec.armFalse, &rec.select})
            canonParts(*parts);
        const size_t id = recs_.size();
        for (size_t i = 0; i < rec.targets.size(); ++i) {
            drivers_[rec.targets[i].dst.sym].emplace_back(id, i);
            symScope_.try_emplace(rec.targets[i].dst.sym, rec.scope);
        }
        recs_.push_back(std::move(rec));
        return id;
    }

    // Value of a select that depends only on parameters (e.g. `Stub ? '0 : x`).
    std::optional<bool> constCondition(const Expression& cond) const {
        if (!evalScope_ || readsSignal(cond))
            return std::nullopt;
        EvalContext context(*evalScope_);
        const auto value = cond.eval(context);
        if (!value || !value.isInteger() || value.integer().hasUnknown())
            return std::nullopt;
        return value.isTrue();
    }

    void fillSources(Rec& rec, const Expression& rhs, uint32_t width) {
        rec.rhs = &rhs;
        rec.kind = classifyRhs(rhs);
        if (rec.kind == RecKind::Mux) {
            const auto& c = stripConversions(rhs).as<ConditionalExpression>();
            if (const auto taken = constCondition(*c.conditions[0].expr)) {
                fillSources(rec, *taken ? c.left() : c.right(), width);
                return;
            }
            flattenSources(*c.conditions[0].expr, 0, width, false, rec.select);
            rec.sources = rec.select;
            flattenSources(c.left(), 0, width, true, rec.armTrue);
            flattenSources(c.right(), 0, width, true, rec.armFalse);
            rec.sources.insert(rec.sources.end(), rec.armTrue.begin(), rec.armTrue.end());
            rec.sources.insert(rec.sources.end(), rec.armFalse.begin(), rec.armFalse.end());
        } else if (rec.kind == RecKind::Logic && !readsSignal(rhs)) {
            rec.kind = RecKind::Wire; // elaboration-time constant (`P + 1`): a tie-off
        } else {
            flattenSources(rhs, 0, width, true, rec.sources);
        }
    }

    void addContinuous(const AssignmentExpression& assign, const std::string& path) {
        Rec rec;
        rec.loc = assign.sourceRange.start();
        rec.scope = path;
        std::vector<Slice> controls;
        flattenTargets(assign.left(), 0, rec.targets, controls);
        if (rec.targets.empty() || assign.isLValueArg())
            return;
        const uint32_t width = assign.left().type ? bitstreamWidth(*assign.left().type) : 1;
        fillSources(rec, assign.right(), width);
        if (!controls.empty())
            rec.kind = RecKind::Logic;
        addRec(std::move(rec));
    }

    const Symbol* evalScope_ = nullptr;

    void visitScope(const Scope& scope, const std::string& path) {
        const Symbol* saved = evalScope_;
        evalScope_ = &scope.asSymbol();
        visitMembers(scope, path);
        evalScope_ = saved;
    }

    void visitMembers(const Scope& scope, const std::string& path) {
        for (const auto& member : scope.members()) {
            if (const auto* assignment = continuous_(member)) {
                addContinuous(*assignment, path);
                continue;
            }
            switch (member.kind) {
            case SymbolKind::Variable: {
                const auto& var = member.as<VariableSymbol>();
                if (var.getInitializer())
                    initialized_.emplace_back(&var, path);
                break;
            }
            case SymbolKind::ProceduralBlock:
                visitBlock(member.as<ProceduralBlockSymbol>(), path);
                break;
            case SymbolKind::Instance: {
                const auto& child = member.as<InstanceSymbol>();
                const std::string childPath = path + "." + std::string(child.name);
                visitPorts(child, path, childPath);
                visitScope(child.body, childPath);
                break;
            }
            case SymbolKind::InstanceArray:
                visitInstanceArray(member.as<InstanceArraySymbol>(), path);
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

    void visitInstanceArray(const InstanceArraySymbol& array, const std::string& path) {
        for (const auto* element : array.elements) {
            if (!element)
                continue;
            if (element->kind == SymbolKind::Instance) {
                const auto& child = element->as<InstanceSymbol>();
                const std::string childPath = child.getHierarchicalPath();
                visitPorts(child, path, childPath);
                visitScope(child.body, childPath);
            } else if (element->kind == SymbolKind::InstanceArray) {
                visitInstanceArray(element->as<InstanceArraySymbol>(), path);
            }
        }
    }

    void visitPorts(const InstanceSymbol& child, const std::string& parentPath, const std::string& childPath) {
        for (const auto* connection : child.getPortConnections()) {
            if (!connection || connection->port.kind != SymbolKind::Port)
                continue;
            const auto& port = connection->port.as<PortSymbol>();
            const auto* internal = port.internalSymbol;
            const auto* expr = connection->getExpression();
            if (!internal || !expr || !internal->isValue())
                continue;
            const auto& value = internal->as<ValueSymbol>();
            symScope_.try_emplace(&value, childPath);
            portSyms_.insert(&value);
            Rec rec;
            rec.loc = expr->sourceRange.start();
            if (port.direction == ArgumentDirection::In) {
                rec.scope = childPath;
                const auto slice = wholeSlice(value);
                rec.targets.push_back({slice, 0});
                fillSources(rec, *expr, slice.width());
            } else if (port.direction == ArgumentDirection::Out && expr->kind == EK::Assignment) {
                rec.scope = parentPath;
                std::vector<Slice> controls;
                flattenTargets(expr->as<AssignmentExpression>().left(), 0, rec.targets, controls);
                const auto slice = wholeSlice(value);
                rec.kind = RecKind::Wire;
                rec.sources.push_back({slice, 0, slice.width(), true});
            } else {
                continue;
            }
            addRec(std::move(rec));
        }
    }

    void visitBlock(const ProceduralBlockSymbol& block, const std::string& path) {
        if (block.procedureKind == ProceduralBlockKind::Initial || block.procedureKind == ProceduralBlockKind::Final)
            return;
        if (block.procedureKind == ProceduralBlockKind::AlwaysLatch) {
            addProcedural(block.getBody(), path, RecKind::Latch, -1);
            return;
        }
        switch (classify(block)) {
        case BlockKind::Combinational:
            addProcedural(block.getBody(), path, RecKind::Logic, -1);
            return;
        case BlockKind::Clocked:
            analyzeFlop(block, path);
            return;
        default:
            return;
        }
    }

    std::vector<size_t> addProcedural(const Statement& stmt, const std::string& path, RecKind kind, int flop,
                                      const Expression* enable = nullptr) {
        std::vector<size_t> ids;
        std::vector<Slice> outer;
        if (enable)
            collectAllRefs(*enable, outer);
        collectAssigns(stmt, outer, [&](const AssignmentExpression& assign, const std::vector<Slice>& controls) {
            Rec rec;
            rec.loc = assign.sourceRange.start();
            rec.scope = path;
            rec.flop = flop;
            std::vector<Slice> targetControls;
            flattenTargets(assign.left(), 0, rec.targets, targetControls);
            std::erase_if(rec.targets, [](const TargetPart& t) { return isLocalVariable(*t.dst.sym); });
            if (rec.targets.empty())
                return;
            const uint32_t width = assign.left().type ? bitstreamWidth(*assign.left().type) : 1;
            if (!assign.isLValueArg())
                fillSources(rec, assign.right(), width);
            if (assign.isCompound())
                flattenSources(assign.left(), 0, width, true, rec.sources);
            for (const auto& c : controls)
                rec.controls.push_back({c, 0, width, false});
            for (const auto& c : targetControls)
                rec.controls.push_back({c, 0, width, false});
            if (kind != RecKind::Logic || !rec.controls.empty() || assign.isCompound())
                rec.kind = kind;
            ids.push_back(addRec(std::move(rec)));
        });
        return ids;
    }

    static void collectEvents(const TimingControl& timing, std::vector<Event>& events, bool& complex) {
        if (timing.kind == TimingControlKind::SignalEvent) {
            const auto& s = timing.as<SignalEventControl>();
            if (s.edge == EdgeKind::None)
                return; // level-sensitive member of an edge list
            auto slice = resolveSlice(s.expr);
            if (!slice || slice->width() != 1) {
                complex = true;
                return;
            }
            // `posedge clk iff en` is a clock enable; the event still clocks.
            events.push_back({canon(*slice), s.edge, false, s.iffCondition});
        } else if (timing.kind == TimingControlKind::EventList) {
            for (const auto* e : timing.as<EventListControl>().events) {
                if (e)
                    collectEvents(*e, events, complex);
            }
        } else {
            complex = true;
        }
    }

    static bool sameSlice(const Slice& a, const Slice& b) { return a.sym == b.sym && a.lo == b.lo && a.hi == b.hi; }

    // Module-local rules are keyed by source location so that a defect in a
    // module instantiated N times is reported once.
    static std::string locKey(slang::SourceLocation loc, std::string_view extra = {}) {
        return fmt::format("{}:{}:{}", loc.buffer().getId(), loc.offset(), extra);
    }

    // Constant text of a reset value, or empty if it reads a signal.
    static std::string resetValueText(const AssignmentExpression& assign) {
        if (assign.isLValueArg())
            return {};
        if (const auto* value = assign.right().getConstant(); value && *value)
            return value->toString();
        return {};
    }

    void analyzeFlop(const ProceduralBlockSymbol& block, const std::string& path) {
        const auto& body = block.getBody();
        if (body.kind != StatementKind::Timed)
            return;
        const auto& timed = body.as<TimedStatement>();
        std::vector<Event> events;
        bool complex = false;
        collectEvents(timed.timing, events, complex);
        if (complex || events.empty())
            return;
        Flop flop;
        flop.block = &block;
        flop.scope = path;
        flop.loc = block.location;
        const int flopId = static_cast<int>(flops_.size());

        // Dual-edge clocks: one signal with both edges (or `edge`).
        std::optional<Slice> dual;
        for (size_t i = 0; i < events.size() && !dual; ++i) {
            if (events[i].edge == EdgeKind::BothEdges)
                dual = events[i].sig;
            for (size_t j = i + 1; j < events.size() && !dual; ++j) {
                if (sameSlice(events[i].sig, events[j].sig) && events[i].edge != events[j].edge)
                    dual = events[i].sig;
            }
        }
        if (dual) {
            const std::string name(dual->sym->name);
            report("dual-edge-clock", locKey(flop.loc), path, name, flop.loc,
                   fmt::format("process is sensitive to both edges of '{}'; a flop cannot be clocked on both "
                               "edges (synthesis rejects or mis-maps it)",
                               name));
        }

        // Leading if-chain on edge signals = async controls. One branch may
        // test several resets at once (`!rst_n || !por_n`).
        const Statement* stmt = unwrap(&timed.stmt);
        std::vector<const Statement*> asyncBranches;
        while (stmt && stmt->kind == StatementKind::Conditional) {
            const auto& c = stmt->as<ConditionalStatement>();
            if (c.conditions.size() != 1 || c.conditions[0].pattern)
                break;
            std::vector<std::pair<Slice, bool>> tests;
            if (!matchTests(*c.conditions[0].expr, false, tests))
                break;
            std::vector<Event*> hits;
            for (auto& test : tests) {
                test.first = canon(test.first);
                auto it = std::find_if(events.begin(), events.end(), [&](const Event& e) {
                    return !e.matched && sameSlice(e.sig, test.first) && (!dual || !sameSlice(e.sig, *dual)) &&
                           std::find(hits.begin(), hits.end(), &e) == hits.end();
                });
                if (it == events.end()) {
                    hits.clear();
                    break;
                }
                hits.push_back(&*it);
            }
            if (hits.empty())
                break;
            for (size_t k = 0; k < hits.size(); ++k) {
                hits[k]->matched = true;
                AsyncCtl ctl;
                ctl.sig = tests[k].first;
                ctl.activeLow = tests[k].second;
                ctl.loc = c.conditions[0].expr->sourceRange.start();
                flop.asyncs.push_back(ctl);
            }
            asyncBranches.push_back(&c.ifTrue);
            stmt = c.ifFalse ? unwrap(c.ifFalse) : nullptr;
        }
        std::vector<const Event*> unmatched;
        for (const auto& e : events) {
            if (!e.matched)
                unmatched.push_back(&e);
        }
        const Expression* clockEnable = nullptr;
        if (dual) {
            flop.clock = *dual;
            flop.edge = EdgeKind::PosEdge;
        } else if (!unmatched.empty()) {
            flop.clock = unmatched.front()->sig;
            flop.edge = unmatched.front()->edge;
            clockEnable = unmatched.front()->iff;
            for (size_t i = 1; i < unmatched.size(); ++i) {
                const std::string name(unmatched[i]->sig.sym->name);
                report("async-reset-unused", locKey(flop.loc, name), path, name, flop.loc,
                       fmt::format("edge event '{}' is in the sensitivity list but no leading if tests it, so it "
                                   "is neither a clock nor an async reset (not synthesizable as a flop)",
                                   name));
            }
        } else {
            return; // every edge is an async control: no clock
        }

        // Async branches: reset values and targets (bit ranges per target).
        std::map<const ValueSymbol*, std::vector<bool>> resetBits;
        // target -> constant value loaded by each branch ("" = non-constant)
        std::map<const ValueSymbol*, std::map<size_t, std::string>> branchValues;
        for (size_t br = 0; br < asyncBranches.size(); ++br) {
            collectAssigns(*asyncBranches[br], {}, [&](const AssignmentExpression& assign, const std::vector<Slice>&) {
                std::vector<TargetPart> targets;
                std::vector<Slice> unused;
                flattenTargets(assign.left(), 0, targets, unused);
                canonTargets(targets);
                std::erase_if(targets, [](const TargetPart& t) { return isLocalVariable(*t.dst.sym); });
                const std::string valueText = resetValueText(assign);
                for (const auto& t : targets) {
                    markBits(resetBits[t.dst.sym], t.dst);
                    auto& values = branchValues[t.dst.sym];
                    if (auto [it, inserted] = values.emplace(br, valueText); !inserted && it->second != valueText)
                        it->second.clear();
                }
                if (!targets.empty() && !assign.isLValueArg() && readsSignal(assign.right()))
                    resetLoads_.push_back({&assign, path, std::string(targets.front().dst.sym->name)});
                Rec rec;
                rec.kind = RecKind::FlopR;
                rec.flop = flopId;
                rec.scope = path;
                rec.loc = assign.sourceRange.start();
                rec.targets = targets;
                if (!rec.targets.empty())
                    addRec(std::move(rec));
            });
        }

        // More than one asynchronous control branch on one flop. Branches that
        // all load the same constant are one reset split in two, not a set and
        // a reset.
        if (asyncBranches.size() > 1) {
            for (const auto& [sym, values] : branchValues) {
                if (values.size() < 2)
                    continue;
                const auto& first = values.begin()->second;
                const bool sameValue = !first.empty() && std::all_of(values.begin(), values.end(),
                                                                     [&](const auto& v) { return v.second == first; });
                if (sameValue)
                    continue;
                const std::string name(sym->name);
                report("async-set-reset", locKey(flop.loc, name), path, name, flop.loc,
                       fmt::format("flop '{}' has more than one asynchronous control (async set and reset); "
                                   "simultaneous assertion and release order are undefined",
                                   name));
            }
        }

        // Functional part: first synchronous condition, D-input records.
        if (stmt) {
            if (const Statement* first = unwrap(stmt); first && first->kind == StatementKind::Conditional) {
                const auto& c = first->as<ConditionalStatement>();
                if (c.conditions.size() == 1 && !c.conditions[0].pattern) {
                    if (auto test = matchTest(*c.conditions[0].expr)) {
                        bool constant = true;
                        size_t count = 0;
                        collectAssigns(c.ifTrue, {}, [&](const AssignmentExpression& a, const std::vector<Slice>&) {
                            ++count;
                            if (a.isLValueArg() || readsSignal(a.right()))
                                constant = false;
                        });
                        if (constant && count > 0)
                            flop.sync =
                                SyncCtl{canon(test->first), test->second, c.conditions[0].expr->sourceRange.start()};
                    }
                }
            }
            flop.recs = addProcedural(*stmt, path, RecKind::FlopD, flopId, clockEnable);
            for (const auto id : flop.recs) {
                for (const auto& t : recs_[id].targets)
                    flop.funcTargets.insert(t.dst.sym);
            }
        }

        // Register bits updated in the functional branch but missing from the
        // reset branch.
        if (!flop.asyncs.empty() && !resetBits.empty()) {
            std::map<const ValueSymbol*, std::vector<bool>> funcBits;
            for (const auto id : flop.recs) {
                for (const auto& t : recs_[id].targets)
                    markBits(funcBits[t.dst.sym], t.dst);
            }
            for (const auto& [sym, bits] : funcBits) {
                const auto it = resetBits.find(sym);
                std::string missing;
                if (it == resetBits.end()) {
                    missing = std::string(sym->name);
                } else {
                    const auto& reset = it->second;
                    uint32_t lo = 0, hi = 0;
                    bool any = false;
                    for (uint32_t k = 0; k < bits.size(); ++k) {
                        if (bits[k] && (k >= reset.size() || !reset[k])) {
                            hi = k;
                            if (!any)
                                lo = k;
                            any = true;
                        }
                    }
                    if (!any)
                        continue;
                    missing = fmt::format("{}[{}:{}]", sym->name, hi, lo);
                }
                const std::string name(sym->name);
                report("partial-reset", locKey(flop.loc, name), path, name, flop.loc,
                       fmt::format("'{}' is assigned in an async-reset process but not in its reset branch: it "
                                   "becomes a flop without reset whose load enable depends on the reset",
                                   missing));
            }
        }
        flops_.push_back(std::move(flop));
    }

    struct ResetLoad {
        const AssignmentExpression* assign;
        std::string scope;
        std::string target;
    };
    std::vector<ResetLoad> resetLoads_;

    // Reset branches that load a signal which is not a tied-off constant.
    void checkResetValues() {
        for (const auto& load : resetLoads_) {
            std::vector<Slice> refs;
            collectAllRefs(load.assign->right(), refs);
            bool constant = true;
            for (const auto& ref : refs) {
                if (isLocalVariable(*ref.sym))
                    continue;
                for (uint32_t k = ref.lo; k <= ref.hi && k < ref.lo + 8 && constant; ++k)
                    constant = trace({ref.sym, k}).kind == RootKind::Const;
            }
            if (constant)
                continue;
            report("async-reset-nonconst", fmt::format("{}", static_cast<const void*>(load.assign)), load.scope,
                   load.target, load.assign->sourceRange.start(),
                   fmt::format("async reset branch of '{}' loads a non-constant value; the reset value of a flop "
                               "must be a constant (synthesis cannot map it to a set/reset flop)",
                               load.target));
        }
    }

    // ---- tracing -------------------------------------------------------------

    std::unordered_map<Bit, Root, BitHash> traceMemo_;
    std::unordered_set<size_t> transparentMux_; // DFT muxes traced through
    std::unordered_set<Bit, BitHash> tracing_;

    struct Cover {
        size_t rec;
        uint32_t resultBit;
    };

    std::vector<Cover> coversOf(const Bit& b) const {
        std::vector<Cover> out;
        auto it = drivers_.find(b.sym);
        if (it == drivers_.end())
            return out;
        for (const auto& [rec, ti] : it->second) {
            const auto& t = recs_[rec].targets[ti];
            if (b.bit >= t.dst.lo && b.bit <= t.dst.hi)
                out.push_back({rec, t.offset + (b.bit - t.dst.lo)});
        }
        return out;
    }

    // Source bits feeding result bit `r` of a part list; false if a
    // non-positional (whole-value) part is involved.
    static bool positionalBits(const std::vector<SourcePart>& parts, uint32_t r, std::vector<Bit>& out) {
        bool exact = true;
        for (const auto& part : parts) {
            if (part.positional) {
                const uint32_t end = part.offset + std::min(part.width, part.src.width());
                if (r >= part.offset && r < end)
                    out.push_back({part.src.sym, part.src.lo + (r - part.offset)});
            } else if (r < part.width) {
                exact = false;
                for (uint32_t k = part.src.lo; k <= part.src.hi && out.size() < kMaxLeafBits; ++k)
                    out.push_back({part.src.sym, k});
            }
        }
        return exact;
    }

    Root trace(Bit b, int depth = 0) {
        b.sym = canon(b.sym);
        if (auto it = traceMemo_.find(b); it != traceMemo_.end())
            return it->second;
        if (depth > kMaxTraceDepth || tracing_.contains(b))
            return Root{RootKind::Unknown, b};
        tracing_.insert(b);
        Root root = traceUncached(b, depth);
        tracing_.erase(b);
        traceMemo_[b] = root;
        return root;
    }

    Root traceUncached(const Bit& b, int depth) {
        if (b.sym->kind != SymbolKind::Variable && b.sym->kind != SymbolKind::Net)
            return Root{RootKind::Const, b}; // parameters, enum values
        const auto covers = coversOf(b);
        if (covers.empty())
            return Root{primaryInputs_.contains(b.sym) ? RootKind::PI : RootKind::Undriven, b};
        if (covers.size() > 1) {
            const int flop = recs_[covers[0].rec].flop;
            bool sameFlop = flop >= 0;
            for (const auto& c : covers)
                sameFlop = sameFlop && recs_[c.rec].flop == flop;
            if (sameFlop)
                return Root{RootKind::Flop, b, 0, 0, flop};
            return Root{RootKind::Logic, b, covers[0].rec, covers[0].resultBit};
        }
        const auto& [recId, r] = covers[0];
        const auto& rec = recs_[recId];
        switch (rec.kind) {
        case RecKind::FlopD:
        case RecKind::FlopR:
            return Root{RootKind::Flop, b, 0, 0, rec.flop};
        case RecKind::Latch:
            return Root{RootKind::Latch, b};
        case RecKind::Wire:
        case RecKind::Invert: {
            std::vector<Bit> src;
            positionalBits(rec.sources, r, src);
            if (src.empty())
                return Root{RootKind::Const, b};
            if (src.size() == 1) {
                Root inner = trace(src[0], depth + 1);
                if (rec.kind == RecKind::Invert)
                    inner.inverted = !inner.inverted;
                return inner;
            }
            return Root{RootKind::Logic, b, recId, r};
        }
        case RecKind::Mux: {
            // A DFT mux (one arm from a scan/test input) is transparent in
            // functional mode: follow the other arm.
            std::vector<Bit> t, f;
            positionalBits(rec.armTrue, r, t);
            positionalBits(rec.armFalse, r, f);
            if (t.size() == 1 && f.size() == 1) {
                const Root rt = trace(t[0], depth + 1);
                const Root rf = trace(f[0], depth + 1);
                auto dft = [&](const Root& x) {
                    return (x.kind == RootKind::PI || x.kind == RootKind::Undriven) && isDftName(x.node.sym->name);
                };
                if (dft(rt) && !dft(rf)) {
                    transparentMux_.insert(recId);
                    Root functional = rf;
                    functional.modeDependent = true;
                    return functional;
                }
                if (dft(rf) && !dft(rt)) {
                    transparentMux_.insert(recId);
                    Root functional = rt;
                    functional.modeDependent = true;
                    return functional;
                }
                // Test-mode select: functional mode is test signal == 0,
                // which picks the false arm unless the select inverts it.
                if (dftSelect(rec)) {
                    transparentMux_.insert(recId);
                    Root functional = selectInverted(rec) ? rt : rf;
                    functional.modeDependent = true;
                    return functional;
                }
            }
            return Root{RootKind::Logic, b, recId, r};
        }
        default:
            return Root{RootKind::Logic, b, recId, r};
        }
    }

    // True if a signal derives (through wiring, logic, or synchronizer flops)
    // from a scan/test-mode signal.
    // A register's own name does not count: a functional flop called
    // `test_q` is judged by what it loads, not by its name.
    bool dftSignal(Bit b, int depth, std::unordered_set<Bit, BitHash>& seen) {
        b.sym = canon(b.sym);
        if (isDftName(b.sym->name)) {
            const auto covers = coversOf(b);
            const bool reg = !covers.empty() && !portSyms_.contains(b.sym) &&
                             std::all_of(covers.begin(), covers.end(), [&](const Cover& c) {
                                 const auto kind = recs_[c.rec].kind;
                                 return kind == RecKind::FlopD || kind == RecKind::FlopR;
                             });
            if (!reg)
                return true;
        }
        if (depth > 6 || !seen.insert(b).second)
            return false;
        for (const auto& c : coversOf(b)) {
            const auto& rec = recs_[c.rec];
            std::vector<Bit> bits;
            positionalBits(rec.sources, c.resultBit, bits);
            for (const auto& x : bits) {
                if (dftSignal(x, depth + 1, seen))
                    return true;
            }
        }
        return false;
    }

    // True if the mux select is the inverse of its (single-bit) source, e.g.
    // `!scan_mode ? clk : tck` or a select driven by `~test_en`.
    bool selectInverted(const Rec& rec) {
        if (!rec.rhs)
            return false;
        const auto& cond = *stripConversions(*rec.rhs).as<ConditionalExpression>().conditions[0].expr;
        const auto test = matchTest(cond);
        if (!test)
            return false;
        const Root root = trace({test->first.sym, test->first.lo});
        return test->second != root.inverted;
    }

    bool dftSelect(const Rec& rec) {
        std::unordered_set<Bit, BitHash> seen;
        for (const auto& part : rec.select) {
            for (uint32_t k = part.src.lo; k <= part.src.hi && k < part.src.lo + 4; ++k) {
                if (dftSignal({part.src.sym, k}, 0, seen))
                    return true;
            }
        }
        return false;
    }

    Key keyOf(const Root& r) const {
        if (r.kind == RootKind::Logic)
            return Key{&recs_[r.rec], r.bit};
        return Key{r.node.sym, r.node.bit};
    }

    // Leaf roots (non-logic) of a logic root, bounded.
    void leafRoots(const Root& root, std::vector<Root>& out, std::set<Key>& seen, int depth = 0) {
        if (root.kind != RootKind::Logic) {
            if (seen.insert(keyOf(root)).second)
                out.push_back(root);
            return;
        }
        if (depth > 8 || !seen.insert(keyOf(root)).second || out.size() > kMaxLeafBits)
            return;
        std::vector<Bit> bits;
        for (const auto& c : coversOf(root.node)) {
            const auto& rec = recs_[c.rec];
            positionalBits(rec.sources, c.resultBit, bits);
            positionalBits(rec.controls, c.resultBit, bits);
        }
        for (const auto& b : bits)
            leafRoots(trace(b), out, seen, depth + 1);
    }

    // ---- per-flop derived facts ---------------------------------------------

    struct FlopFacts {
        Root clock;
        std::vector<Root> resets; // parallel to Flop::asyncs
        std::optional<Root> sync;
        bool syncStage = false;
    };
    std::vector<FlopFacts> facts_;

    std::unordered_map<Bit, int, BitHash> depthMemo_;

    // Reset-synchronizer depth of a flop output bit: 1 for a flop that loads a
    // constant, k+1 for a flop that copies stage k on the same clock and reset.
    int syncDepth(const Bit& q, int guard = 0) {
        if (auto it = depthMemo_.find(q); it != depthMemo_.end())
            return it->second;
        depthMemo_[q] = 0;
        int depth = 0;
        const Root qr = trace(q);
        if (qr.kind == RootKind::Flop && guard < 16) {
            const auto& f = flops_[qr.flop];
            if (f.asyncs.size() == 1) {
                const auto covers = coversOf(q);
                std::vector<Bit> data;
                bool clean = true;
                bool any = false;
                for (const auto& c : covers) {
                    const auto& rec = recs_[c.rec];
                    if (rec.kind != RecKind::FlopD)
                        continue;
                    any = true;
                    if (!rec.controls.empty() || !rec.rhs || classifyRhs(*rec.rhs) != RecKind::Wire)
                        clean = false;
                    if (!positionalBits(rec.sources, c.resultBit, data))
                        clean = false;
                }
                if (any && clean) {
                    bool constant = true;
                    for (const auto& d : data)
                        constant = constant && trace(d).kind == RootKind::Const;
                    if (constant) {
                        depth = 1;
                    } else if (data.size() == 1) {
                        // A stage copies one bit: from the previous stage on
                        // the same clock and reset (chain), or from a foreign
                        // flop / input (synchronizer head).
                        const Root dr = trace(data[0]);
                        if (dr.kind == RootKind::Flop && !dr.inverted && !(dr.node == q)) {
                            const bool chain = dr.flop == qr.flop || (flops_[dr.flop].asyncs.size() == 1 &&
                                                                      sameKey(clockKey(qr.flop), clockKey(dr.flop)) &&
                                                                      sameKey(resetKey(qr.flop), resetKey(dr.flop)));
                            if (chain) {
                                depth = 1 + syncDepth(dr.node, guard + 1);
                                syncPred_[q] = dr.node;
                            } else {
                                depth = 1;
                            }
                        } else if ((dr.kind == RootKind::PI || dr.kind == RootKind::Undriven) && !dr.inverted) {
                            depth = 1;
                        }
                    }
                }
            }
        }
        depthMemo_[q] = depth;
        return depth;
    }

    std::unordered_map<Bit, Bit, BitHash> syncPred_;

    static bool sameKey(const std::optional<Key>& a, const std::optional<Key>& b) { return a && b && *a == *b; }

    std::optional<Key> clockKey(int flop) const { return keyOf(facts_[flop].clock); }

    std::optional<Key> resetKey(int flop) const {
        if (facts_[flop].resets.size() != 1)
            return std::nullopt;
        return keyOf(facts_[flop].resets[0]);
    }

    // All bits a flop drives (bounded), for synchronizer classification.
    std::vector<Bit> flopBits(const Flop& f) const {
        std::vector<Bit> bits;
        for (const auto id : f.recs) {
            for (const auto& t : recs_[id].targets) {
                for (uint32_t k = t.dst.lo; k <= t.dst.hi && bits.size() <= kMaxLeafBits; ++k)
                    bits.push_back({t.dst.sym, k});
            }
        }
        return bits;
    }

    // ---- clock domains -----------------------------------------------------

    std::unordered_set<Key, KeyHash> knownClocks_;
    std::map<Key, std::set<Key>> domainMemo_;

    bool clockish(const Root& r) const {
        if (r.kind == RootKind::Logic || r.kind == RootKind::Const || r.kind == RootKind::Latch)
            return false;
        return knownClocks_.contains(keyOf(r)) || isClockName(r.node.sym->name);
    }

    std::set<Key> domain(const Root& r, int depth = 0) {
        const Key k = keyOf(r);
        if (auto it = domainMemo_.find(k); it != domainMemo_.end())
            return it->second;
        domainMemo_[k] = {};
        std::set<Key> out;
        switch (r.kind) {
        case RootKind::PI:
        case RootKind::Undriven:
        case RootKind::Unknown:
            out.insert(k);
            break;
        case RootKind::Flop:
            if (depth < 16)
                out = domain(facts_[r.flop].clock, depth + 1);
            break;
        case RootKind::Logic: {
            std::vector<Root> leaves;
            std::set<Key> seen;
            leafRoots(r, leaves, seen);
            // Prefer clock-like leaves; otherwise inputs over flops (flops in a
            // clock cone are usually selects or enables).
            bool anyClock = false, anyInput = false;
            for (const auto& l : leaves) {
                anyClock = anyClock || clockish(l);
                anyInput = anyInput || l.kind == RootKind::PI || l.kind == RootKind::Undriven;
            }
            for (const auto& l : leaves) {
                if (l.kind == RootKind::Latch || l.kind == RootKind::Const)
                    continue;
                if (anyClock ? !clockish(l) : (anyInput && l.kind == RootKind::Flop))
                    continue;
                if (depth < 16) {
                    auto d = domain(l, depth + 1);
                    out.insert(d.begin(), d.end());
                }
            }
            break;
        }
        default:
            break;
        }
        domainMemo_[k] = out;
        return out;
    }

    bool sameDomain(int a, int b) {
        const auto da = domain(facts_[a].clock);
        const auto db = domain(facts_[b].clock);
        return std::any_of(da.begin(), da.end(), [&](const Key& k) { return db.contains(k); });
    }

    // ---- rule evaluation ---------------------------------------------------

    void analyze() {
        facts_.resize(flops_.size());
        for (size_t i = 0; i < flops_.size(); ++i) {
            const auto& f = flops_[i];
            facts_[i].clock = trace({f.clock.sym, f.clock.lo});
            for (const auto& a : f.asyncs)
                facts_[i].resets.push_back(trace({a.sig.sym, a.sig.lo}));
            if (f.sync)
                facts_[i].sync = trace({f.sync->sig.sym, f.sync->sig.lo});
            if (facts_[i].clock.kind != RootKind::Logic)
                knownClocks_.insert(keyOf(facts_[i].clock));
        }
        // Reset synchronizer stages: chains that end in a flop used as an
        // asynchronous reset.
        std::unordered_set<Bit, BitHash> members;
        for (const auto& facts : facts_) {
            for (const auto& rr : facts.resets) {
                if (rr.kind != RootKind::Flop)
                    continue;
                Bit b = rr.node;
                for (int n = 0; n < 16 && syncDepth(b) > 0 && members.insert(b).second; ++n) {
                    auto it = syncPred_.find(b);
                    if (it == syncPred_.end())
                        break;
                    b = it->second;
                }
            }
        }
        for (size_t i = 0; i < flops_.size(); ++i) {
            if (flops_[i].asyncs.size() != 1)
                continue;
            const auto bits = flopBits(flops_[i]);
            if (bits.empty() || bits.size() > kMaxLeafBits)
                continue;
            bool all = true;
            for (const auto& b : bits)
                all = all && members.contains(b);
            facts_[i].syncStage = all;
        }
        checkResetValues();
        checkResets();
        checkClocks();
        checkDataUse();
        checkResetCrossings();
        checkInitializers();
    }

    std::string describe(const Root& r) const {
        switch (r.kind) {
        case RootKind::PI:
            return fmt::format("primary input '{}'", fullName(r.node));
        case RootKind::Flop:
            return fmt::format("flop '{}'", fullName(r.node));
        case RootKind::Logic:
            return fmt::format("combinational logic driving '{}'", fullName(r.node));
        case RootKind::Latch:
            return fmt::format("latch '{}'", fullName(r.node));
        default:
            return fmt::format("'{}'", fullName(r.node));
        }
    }

    std::unordered_set<Key, KeyHash> asyncRootKeys_;

    void checkResets() {
        std::map<Key, std::pair<int, int>> polarity; // first flop seen per effective polarity
        for (size_t i = 0; i < flops_.size(); ++i) {
            const auto& f = flops_[i];
            const auto& facts = facts_[i];
            for (size_t a = 0; a < f.asyncs.size(); ++a) {
                const Root& rr = facts.resets[a];
                asyncRootKeys_.insert(keyOf(rr));
                if (rr.kind == RootKind::Const)
                    continue;
                const bool effLow = f.asyncs[a].activeLow != rr.inverted;
                auto& pol = polarity.try_emplace(keyOf(rr), -1, -1).first->second;
                int& slot = effLow ? pol.first : pol.second;
                if (slot < 0)
                    slot = static_cast<int>(i);
                if (pol.first >= 0 && pol.second >= 0 && rr.kind != RootKind::Logic) {
                    const std::string name(f.asyncs[a].sig.sym->name);
                    report("reset-polarity", keyString(keyOf(rr)), f.scope, name, f.loc,
                           fmt::format("reset {} is used active-low on some flops and active-high on others",
                                       describe(rr)));
                }
            }
        }
        for (size_t i = 0; i < flops_.size(); ++i) {
            const auto& f = flops_[i];
            const auto& facts = facts_[i];
            for (size_t a = 0; a < f.asyncs.size(); ++a) {
                const Root& rr = facts.resets[a];
                const std::string pin(f.asyncs[a].sig.sym->name);
                if (rr.kind == RootKind::Logic) {
                    const auto& rec = recs_[rr.rec];
                    report("reset-comb-logic", keyString(keyOf(rr)), rec.scope, bitName(rr.node), rec.loc,
                           fmt::format("asynchronous reset '{}' is driven by combinational logic ('{}'); it can "
                                       "glitch and its release is not synchronized",
                                       pin, fullName(rr.node)));
                    continue;
                }
                if (facts.syncStage)
                    continue;
                if (rr.kind == RootKind::PI && !isDftName(rr.node.sym->name)) {
                    const auto dom = domain(facts.clock);
                    const std::string domKey = keyString(keyOf(facts.clock));
                    report("reset-unsynchronized", keyString(keyOf(rr)) + "@" + domKey, f.scope, pin, f.loc,
                           fmt::format("asynchronous reset from {} reaches flops clocked by '{}' without a reset "
                                       "synchronizer; its de-assertion is asynchronous to that clock",
                                       describe(rr), std::string(f.clock.sym->name)));
                } else if (rr.kind == RootKind::Flop) {
                    classifyResetFlop(rr);
                    if (!sameDomain(static_cast<int>(i), rr.flop)) {
                        report("reset-clock-domain", keyString(keyOf(rr)) + "@" + keyString(keyOf(facts.clock)),
                               f.scope, pin, f.loc,
                               fmt::format("asynchronous reset from {} is released by clock '{}' but used by flops "
                                           "clocked by '{}' (asynchronous domain)",
                                           describe(rr), std::string(flops_[rr.flop].clock.sym->name),
                                           std::string(f.clock.sym->name)));
                    }
                }
            }
        }
        // Synchronous reset conditions.
        for (size_t i = 0; i < flops_.size(); ++i) {
            const auto& f = flops_[i];
            const auto& facts = facts_[i];
            if (!f.sync || !facts.sync)
                continue;
            const Root& sr = *facts.sync;
            const std::string name(f.sync->sig.sym->name);
            const bool asyncElsewhere = sr.kind != RootKind::Logic && asyncRootKeys_.contains(keyOf(sr));
            bool ownAsync = false;
            for (const auto& rr : facts.resets)
                ownAsync = ownAsync || keyOf(rr) == keyOf(sr);
            if (ownAsync)
                continue;
            // A reset by structure (async elsewhere) or a primary reset input.
            const bool resetLike =
                asyncElsewhere || (sr.kind == RootKind::PI && (isResetName(name) || isResetName(sr.node.sym->name)));
            if (asyncElsewhere) {
                report("reset-sync-async", keyString(keyOf(sr)), f.scope, name, f.sync->loc,
                       fmt::format("reset {} is used as an asynchronous reset on some flops and as a synchronous "
                                   "reset here",
                                   describe(sr)));
            }
            if (!f.asyncs.empty() && resetLike) {
                report("mixed-sync-async-reset", fmt::format("{}", static_cast<const void*>(f.block)), f.scope, name,
                       f.sync->loc,
                       fmt::format("flop process has both an asynchronous reset ('{}') and a synchronous reset "
                                   "('{}')",
                                   std::string(f.asyncs[0].sig.sym->name), name));
            }
            const bool named = isResetName(name) || (sr.kind != RootKind::Logic && isResetName(sr.node.sym->name));
            if ((resetLike || named) && sr.kind == RootKind::Flop && !sameDomain(static_cast<int>(i), sr.flop)) {
                report("reset-clock-domain", keyString(keyOf(sr)) + "@" + keyString(keyOf(facts.clock)), f.scope, name,
                       f.sync->loc,
                       fmt::format("synchronous reset from {} is generated by clock '{}' but used by flops clocked "
                                   "by '{}' without synchronization",
                                   describe(sr), std::string(flops_[sr.flop].clock.sym->name),
                                   std::string(f.clock.sym->name)));
            }
        }
    }

    // A flop output used as an asynchronous reset: synchronizer chain (ok),
    // single-stage synchronizer, logic inside the chain, or internal reset.
    void classifyResetFlop(const Root& rr) {
        const int depth = syncDepth(rr.node);
        if (depth >= 2)
            return;
        const auto& g = flops_[rr.flop];
        const std::string key = keyString(keyOf(rr));
        if (depth == 1) {
            report("reset-sync-stages", key, g.scope, bitName(rr.node), g.loc,
                   fmt::format("reset synchronizer output '{}' has a single flop stage; at least two are needed "
                               "to filter metastability on reset release",
                               fullName(rr.node)));
            return;
        }
        // Logic between synchronizer stages: the D cone holds a stage on the
        // same clock and reset.
        std::vector<Root> leaves;
        std::set<Key> seen;
        for (const auto& c : coversOf(rr.node)) {
            const auto& rec = recs_[c.rec];
            if (rec.kind != RecKind::FlopD)
                continue;
            std::vector<Bit> bits;
            positionalBits(rec.sources, c.resultBit, bits);
            positionalBits(rec.controls, c.resultBit, bits);
            for (const auto& b : bits)
                leafRoots(trace(b), leaves, seen);
        }
        bool synchronous = !leaves.empty();
        bool synchronized = false;
        for (const auto& l : leaves) {
            if (l.kind == RootKind::Const)
                continue;
            if (l.kind != RootKind::Flop || !sameDomain(l.flop, rr.flop)) {
                synchronous = false;
                continue;
            }
            const int d = syncDepth(l.node);
            synchronized = synchronized || d >= 2;
            if (!(l.node == rr.node) && d == 1 && sameKey(clockKey(l.flop), clockKey(rr.flop)) &&
                sameKey(resetKey(l.flop), resetKey(rr.flop))) {
                report("reset-sync-logic", key, g.scope, bitName(rr.node), g.loc,
                       fmt::format("combinational logic between reset synchronizer stage '{}' and output '{}' "
                                   "defeats the synchronizer",
                                   fullName(l.node), fullName(rr.node)));
                return;
            }
        }
        // A reset controller register: registered logic of already
        // synchronized resets in its own clock domain, or same-domain logic
        // (a reset stretcher / counter) on a flop whose own async reset is a
        // synchronized reset of that domain.
        bool ownSynchronized = false;
        if (facts_[rr.flop].resets.size() == 1) {
            const Root& own = facts_[rr.flop].resets[0];
            ownSynchronized = own.kind == RootKind::Flop && !(own.node == rr.node) && syncDepth(own.node) >= 2 &&
                              sameDomain(own.flop, rr.flop);
        }
        if (synchronous && (synchronized || ownSynchronized))
            return;
        report("reset-internal", key, g.scope, bitName(rr.node), g.loc,
               fmt::format("asynchronous reset is generated internally by flop '{}' instead of a primary reset or "
                           "a reset synchronizer",
                           fullName(rr.node)));
    }

    // Clock expression analysis for logic driving a clock pin.
    struct ClockTerm {
        std::set<Key> domains;
        bool carries = false;
        bool gated = false;
    };

    std::set<size_t> clockLogicDone_;

    ClockTerm clockLeaf(const Expression& e, int depth) {
        ClockTerm term;
        auto slice = resolveSlice(e);
        if (!slice || slice->width() != 1 || !isWiring(e))
            return term;
        const Root r = trace({slice->sym, slice->lo});
        if (r.kind == RootKind::Logic) {
            if (depth > 6)
                return term;
            const auto& rec = recs_[r.rec];
            if (rec.rhs && rec.kind != RecKind::Latch && rec.flop < 0)
                return clockExpr(*rec.rhs, depth + 1);
            return term;
        }
        if (clockish(r)) {
            term.carries = true;
            term.domains = domain(r);
        }
        return term;
    }

    // Enable of a clock gate is glitch-safe if it comes from a latch or, for
    // AND gating, a negedge flop (OR gating: posedge flop) on the same clock.
    bool safeEnable(const Expression& e, const ClockTerm& clk, bool andGate) {
        std::vector<Slice> refs;
        collectAllRefs(e, refs);
        if (refs.empty())
            return true;
        for (const auto& ref : refs) {
            for (uint32_t k = ref.lo; k <= ref.hi && k < ref.lo + 8; ++k) {
                const Root r = trace({ref.sym, k});
                if (r.kind == RootKind::Latch || r.kind == RootKind::Const)
                    continue;
                if (r.kind == RootKind::Flop) {
                    const auto& g = flops_[r.flop];
                    const bool neg = g.edge == EdgeKind::NegEdge;
                    const auto d = domain(facts_[r.flop].clock);
                    const bool same =
                        std::any_of(d.begin(), d.end(), [&](const Key& x) { return clk.domains.contains(x); });
                    if (same && neg == andGate)
                        continue;
                }
                return false;
            }
        }
        return true;
    }

    ClockTerm clockExpr(const Expression& expr, int depth) {
        const auto& e = stripConversions(expr);
        if (isWiring(e))
            return clockLeaf(e, depth);
        if (e.kind == EK::UnaryOp) {
            const auto& u = e.as<UnaryExpression>();
            if (u.op == UnaryOperator::BitwiseNot || u.op == UnaryOperator::LogicalNot)
                return clockExpr(u.operand(), depth);
            return {};
        }
        if (e.kind == EK::ConditionalOp) {
            const auto& c = e.as<ConditionalExpression>();
            ClockTerm t = clockExpr(c.left(), depth);
            ClockTerm f = clockExpr(c.right(), depth);
            ClockTerm out;
            out.carries = t.carries || f.carries;
            out.domains = t.domains;
            out.domains.insert(f.domains.begin(), f.domains.end());
            if (t.carries && f.carries) {
                const bool disjoint = std::none_of(t.domains.begin(), t.domains.end(),
                                                   [&](const Key& k) { return f.domains.contains(k); });
                if (disjoint)
                    pendingClockIssue_ = {"clock-mux", "clocks from different sources are switched by a plain "
                                                       "combinational mux; the output can glitch when the select "
                                                       "changes"};
            }
            return out;
        }
        if (e.kind == EK::BinaryOp) {
            const auto& b = e.as<BinaryExpression>();
            const bool andOp = b.op == BinaryOperator::BinaryAnd || b.op == BinaryOperator::LogicalAnd;
            const bool orOp = b.op == BinaryOperator::BinaryOr || b.op == BinaryOperator::LogicalOr;
            const bool xorOp = b.op == BinaryOperator::BinaryXor || b.op == BinaryOperator::BinaryXnor;
            if (!andOp && !orOp && !xorOp)
                return {};
            ClockTerm l = clockExpr(b.left(), depth);
            ClockTerm r = clockExpr(b.right(), depth);
            ClockTerm out;
            out.carries = l.carries || r.carries;
            out.domains = l.domains;
            out.domains.insert(r.domains.begin(), r.domains.end());
            if (l.carries && r.carries) {
                if (!(orOp && l.gated && r.gated))
                    pendingClockIssue_ = {"clock-converge", "two clock signals are combined in combinational "
                                                            "logic and the result clocks flops"};
                out.gated = l.gated && r.gated;
            } else if (l.carries || r.carries) {
                const auto& clk = l.carries ? l : r;
                const auto& en = l.carries ? b.right() : b.left();
                if (xorOp || !safeEnable(en, clk, andOp))
                    pendingClockIssue_ = {"clock-gating-no-icg", "clock is gated by plain combinational logic "
                                                                 "without a latch-based clock gate; the gated clock "
                                                                 "can glitch"};
                out.gated = true;
            }
            return out;
        }
        return {};
    }

    std::optional<std::pair<std::string, std::string>> pendingClockIssue_;
    std::unordered_set<Key, KeyHash> clockRootKeys_;
    std::unordered_set<Key, KeyHash> clockLogicKeys_;

    void checkClocks() {
        for (size_t i = 0; i < flops_.size(); ++i) {
            const auto& f = flops_[i];
            const Root& cr = facts_[i].clock;
            const std::string pin(f.clock.sym->name);
            if (cr.kind != RootKind::Logic)
                clockRootKeys_.insert(keyOf(cr));
            if (cr.kind == RootKind::Const && !cr.modeDependent) {
                report("clock-tied-constant", keyString(keyOf(cr)), f.scope, pin, f.loc,
                       fmt::format("clock '{}' traces to constant '{}'; the flop has no recurring sampling edge", pin,
                                   fullName(cr.node)));
            } else if (cr.kind == RootKind::Flop) {
                report("derived-clock", keyString(keyOf(cr)), f.scope, pin, f.loc,
                       fmt::format("clock '{}' is generated internally by {}; derived clocks must be declared and "
                                   "balanced, prefer a clock enable",
                                   pin, describe(cr)));
            } else if (cr.kind == RootKind::Logic) {
                clockLogicKeys_.insert(keyOf(cr));
                if (!clockLogicDone_.insert(cr.rec).second)
                    continue;
                const auto& rec = recs_[cr.rec];
                if (!rec.rhs || rec.kind == RecKind::Latch || rec.flop >= 0)
                    continue;
                pendingClockIssue_.reset();
                clockExpr(*rec.rhs, 0);
                if (pendingClockIssue_) {
                    report(pendingClockIssue_->first, keyString(keyOf(cr)), rec.scope, bitName(cr.node), rec.loc,
                           fmt::format("'{}' clocks flops (e.g. '{}'): {}", fullName(cr.node), pin,
                                       pendingClockIssue_->second));
                }
            }
        }
        for (size_t i = 0; i < flops_.size(); ++i) {
            const auto& f = flops_[i];
            for (size_t a = 0; a < f.asyncs.size(); ++a) {
                const Root& rr = facts_[i].resets[a];
                if (rr.kind == RootKind::Logic || rr.kind == RootKind::Const)
                    continue;
                if (clockRootKeys_.contains(keyOf(rr))) {
                    const std::string pin(f.asyncs[a].sig.sym->name);
                    report("clock-as-reset", keyString(keyOf(rr)), f.scope, pin, f.loc,
                           fmt::format("{} is used both as a clock and as the asynchronous reset of this flop",
                                       describe(rr)));
                }
            }
        }
    }

    // ---- clock / reset used as data ---------------------------------------

    // Records belonging to reset or clock generation are not "data" readers.
    std::unordered_set<size_t> controlPathRecs_;

    void markCone(const Root& root, int flopLevels) {
        std::vector<Bit> work;
        auto pushRec = [&](size_t id, uint32_t r) {
            if (!controlPathRecs_.insert(id).second)
                return;
            const auto& rec = recs_[id];
            std::vector<Bit> bits;
            positionalBits(rec.sources, r, bits);
            positionalBits(rec.controls, r, bits);
            work.insert(work.end(), bits.begin(), bits.end());
        };
        std::unordered_set<Bit, BitHash> seen;
        std::vector<std::pair<Bit, int>> stack;
        auto start = root.node;
        stack.push_back({start, flopLevels});
        size_t steps = 0;
        while (!stack.empty() && steps++ < 4 * kMaxConeSteps) {
            auto [b, levels] = stack.back();
            stack.pop_back();
            if (!seen.insert(b).second)
                continue;
            for (const auto& c : coversOf(b)) {
                const auto& rec = recs_[c.rec];
                if ((rec.kind == RecKind::FlopD || rec.kind == RecKind::FlopR) && levels <= 0)
                    continue;
                work.clear();
                pushRec(c.rec, c.resultBit);
                const int next = (rec.kind == RecKind::FlopD || rec.kind == RecKind::FlopR) ? levels - 1 : levels;
                for (const auto& w : work)
                    stack.push_back({w, next});
            }
        }
    }

    void checkDataUse() {
        std::unordered_map<Bit, Root, BitHash> resetAlias, clockAlias;
        std::unordered_set<const ValueSymbol*> resetSyms, clockSyms;
        std::unordered_set<Key, KeyHash> resetKeys;
        for (const auto& facts : facts_) {
            for (const auto& rr : facts.resets) {
                if (rr.kind == RootKind::Logic)
                    markCone(rr, 3);
                else if (rr.kind == RootKind::PI || rr.kind == RootKind::Flop || rr.kind == RootKind::Undriven)
                    resetKeys.insert(keyOf(rr));
                if (rr.kind == RootKind::Flop)
                    markCone(rr, 3);
            }
            if (facts.clock.kind == RootKind::Logic || facts.clock.kind == RootKind::Flop)
                markCone(facts.clock, facts.clock.kind == RootKind::Flop ? 1 : 0);
        }
        for (const auto& [bit, root] : traceMemo_) {
            if (root.kind == RootKind::Logic || root.kind == RootKind::Const)
                continue;
            const Key k = keyOf(root);
            if (resetKeys.contains(k)) {
                resetAlias[bit] = root;
                resetSyms.insert(bit.sym);
            }
            if (clockRootKeys_.contains(k)) {
                clockAlias[bit] = root;
                clockSyms.insert(bit.sym);
            }
        }
        for (size_t id = 0; id < recs_.size(); ++id) {
            const auto& rec = recs_[id];
            if (rec.kind == RecKind::Wire || rec.kind == RecKind::FlopR || rec.kind == RecKind::Latch ||
                controlPathRecs_.contains(id) || transparentMux_.contains(id))
                continue;
            // A reset leaving through an output port named as a reset is
            // exported for use elsewhere; an inverted reset on any other output
            // (`busy = !rst_q`) is a status read.
            bool toOutputs = !rec.targets.empty();
            bool resetNamed = true;
            for (const auto& t : rec.targets) {
                toOutputs = toOutputs && primaryOutputs_.contains(t.dst.sym);
                resetNamed = resetNamed && isResetName(t.dst.sym->name);
            }
            const bool exported = toOutputs && resetNamed;
            if (rec.kind == RecKind::Invert && (!toOutputs || exported))
                continue;
            for (const auto& part : rec.sources) {
                bool r = !exported && resetSyms.contains(part.src.sym);
                bool c = rec.kind != RecKind::Invert && clockSyms.contains(part.src.sym);
                if (!r && !c)
                    continue;
                for (uint32_t k = part.src.lo; k <= part.src.hi && (r || c); ++k) {
                    const Bit b{part.src.sym, k};
                    if (r) {
                        if (auto it = resetAlias.find(b); it != resetAlias.end()) {
                            report("reset-as-data", keyString(keyOf(it->second)) + "@" + std::to_string(id), rec.scope,
                                   std::string(part.src.sym->name), rec.loc,
                                   fmt::format("asynchronous reset {} is also read as functional data here",
                                               describe(it->second)));
                            r = false;
                        }
                    }
                    if (c) {
                        if (auto it = clockAlias.find(b); it != clockAlias.end()) {
                            report("clock-as-data", keyString(keyOf(it->second)) + "@" + std::to_string(id), rec.scope,
                                   std::string(part.src.sym->name), rec.loc,
                                   fmt::format("{} clocks flops and is also read as data here", describe(it->second)));
                            c = false;
                        }
                    }
                }
            }
        }
    }

    // ---- reset-domain crossings ------------------------------------------

    std::map<Key, Key> groupMemo_;

    // Reset group: a synchronized reset belongs to the group of the reset that
    // drives its synchronizer.
    Key resetGroup(const Root& r, int depth = 0) {
        const Key k = keyOf(r);
        if (auto it = groupMemo_.find(k); it != groupMemo_.end())
            return it->second;
        groupMemo_[k] = k;
        Key g = k;
        if (r.kind == RootKind::Flop && depth < 8 && syncDepth(r.node) > 0 && facts_[r.flop].resets.size() == 1 &&
            facts_[r.flop].resets[0].kind != RootKind::Const)
            g = resetGroup(facts_[r.flop].resets[0], depth + 1);
        groupMemo_[k] = g;
        if (g == k)
            groupRoots_.emplace(k, r);
        return g;
    }

    std::map<Key, Root> groupRoots_;
    std::map<Key, std::set<Key>> ancMemo_;

    // Reset groups whose assertion forces this group into reset: the async
    // reset of a reset-generating flop, resets read by its D cone (through up
    // to three flop stages, e.g. a parent reset synchronized as data), and
    // the leaves of reset logic.
    std::set<Key> ancestors(const Key& group, int depth = 0) {
        if (auto it = ancMemo_.find(group); it != ancMemo_.end())
            return it->second;
        ancMemo_[group] = {};
        std::set<Key> parents;
        auto rootIt = groupRoots_.find(group);
        if (rootIt != groupRoots_.end() && depth < 8) {
            const Root root = rootIt->second;
            if (root.kind == RootKind::Logic) {
                std::vector<Root> leaves;
                std::set<Key> seen;
                leafRoots(root, leaves, seen);
                for (const auto& l : leaves) {
                    if (l.kind != RootKind::Const)
                        parents.insert(resetGroup(l));
                }
            } else if (root.kind == RootKind::Flop) {
                for (const auto& rr : facts_[root.flop].resets) {
                    if (rr.kind != RootKind::Const)
                        for (const auto& g : resetGroups(rr))
                            parents.insert(g);
                }
                std::unordered_set<Bit, BitHash> seen;
                std::vector<std::pair<Bit, int>> stack{{root.node, 4}};
                size_t steps = 0;
                while (!stack.empty() && steps++ < 4 * kMaxConeSteps) {
                    auto [b, levels] = stack.back();
                    stack.pop_back();
                    if (!seen.insert(b).second)
                        continue;
                    if (!(b == root.node)) {
                        const Root br = trace(b);
                        if (br.kind != RootKind::Logic && br.kind != RootKind::Const &&
                            asyncRootKeys_.contains(keyOf(br)))
                            parents.insert(resetGroup(br));
                    }
                    for (const auto& c : coversOf(b)) {
                        const auto& rec = recs_[c.rec];
                        const bool flop = rec.kind == RecKind::FlopD || rec.kind == RecKind::FlopR;
                        if (flop && levels <= 0)
                            continue;
                        std::vector<Bit> bits;
                        positionalBits(rec.sources, c.resultBit, bits);
                        positionalBits(rec.controls, c.resultBit, bits);
                        for (const auto& w : bits)
                            stack.push_back({w, flop ? levels - 1 : levels});
                    }
                }
            }
        }
        parents.erase(group);
        std::set<Key> all = parents;
        for (const auto& p : parents) {
            const auto up = ancestors(p, depth + 1);
            all.insert(up.begin(), up.end());
        }
        ancMemo_[group] = all;
        return all;
    }

    // A crossing from source group `src` into destination group `dst` is safe
    // when asserting the source reset also resets the destination (the source
    // is the destination's group or one of its ancestors). The reverse order
    // (destination is the parent) is safe only when the child reset is a
    // reset-controller register, whose assertion the controller sequences; a
    // child reset made by combinational logic (`parent & sw_rst_n`) can assert
    // alone at any time.
    bool resetCovers(const Key& dst, const Key& src) {
        if (dst == src || ancestors(dst).contains(src))
            return true;
        const auto root = groupRoots_.find(src);
        return root != groupRoots_.end() && root->second.kind == RootKind::Flop && ancestors(src).contains(dst);
    }

    std::set<Key> resetGroups(const Root& r) {
        std::set<Key> out;
        if (r.kind == RootKind::Logic) {
            std::vector<Root> leaves;
            std::set<Key> seen;
            leafRoots(r, leaves, seen);
            for (const auto& l : leaves)
                out.insert(resetGroup(l));
        }
        out.insert(resetGroup(r));
        return out;
    }

    // Source flops in the combinational data cone of `parts`.
    void sourceFlops(const std::vector<SourcePart>& parts, std::map<int, std::set<const ValueSymbol*>>& out,
                     std::set<Key>* roots = nullptr) {
        std::vector<Slice> work;
        for (const auto& p : parts)
            work.push_back(p.src);
        std::set<std::tuple<const ValueSymbol*, uint32_t, uint32_t>> seen;
        size_t steps = 0;
        while (!work.empty() && steps++ < kMaxConeSteps) {
            const Slice s = work.back();
            work.pop_back();
            if (!seen.emplace(s.sym, s.lo, s.hi).second)
                continue;
            auto it = drivers_.find(s.sym);
            if (it == drivers_.end()) {
                if (roots)
                    for (uint32_t k = s.lo; k <= s.hi && k < s.lo + 4; ++k)
                        roots->insert(Key{s.sym, k});
                continue;
            }
            for (const auto& [id, ti] : it->second) {
                const auto& rec = recs_[id];
                const auto& t = rec.targets[ti];
                const uint32_t lo = std::max(t.dst.lo, s.lo), hi = std::min(t.dst.hi, s.hi);
                if (lo > hi)
                    continue;
                if (rec.kind == RecKind::FlopD || rec.kind == RecKind::FlopR) {
                    out[rec.flop].insert(s.sym);
                    if (roots)
                        roots->insert(Key{s.sym, lo});
                    continue;
                }
                if (rec.kind == RecKind::Latch)
                    continue;
                const uint32_t r0 = t.offset + (lo - t.dst.lo), r1 = t.offset + (hi - t.dst.lo);
                auto addParts = [&](const std::vector<SourcePart>& ps) {
                    for (const auto& p : ps) {
                        if (p.positional) {
                            const uint32_t pe = p.offset + std::min(p.width, p.src.width());
                            const uint32_t a = std::max(r0, p.offset), b2 = std::min(r1 + 1, pe);
                            if (a < b2)
                                work.push_back({p.src.sym, p.src.lo + (a - p.offset), p.src.lo + (b2 - 1 - p.offset)});
                        } else {
                            work.push_back(p.src);
                        }
                    }
                };
                addParts(rec.sources);
                addParts(rec.controls);
            }
        }
    }

    // True if a flop's value reaches a primary output through combinational
    // logic only (its corruption escapes the design while the source resets).
    void ensureReaders() {
        if (readers_.empty()) {
            for (size_t id = 0; id < recs_.size(); ++id) {
                const auto& rec = recs_[id];
                if (rec.kind == RecKind::FlopD || rec.kind == RecKind::FlopR || rec.kind == RecKind::Latch)
                    continue;
                for (const auto& part : rec.sources)
                    readers_[part.src.sym].push_back(id);
                for (const auto& part : rec.controls)
                    readers_[part.src.sym].push_back(id);
            }
        }
    }

    bool reachesOutput(const Flop& f) {
        ensureReaders();
        std::vector<const ValueSymbol*> work(f.funcTargets.begin(), f.funcTargets.end());
        std::unordered_set<const ValueSymbol*> seen;
        size_t steps = 0;
        while (!work.empty() && steps++ < kMaxConeSteps) {
            const auto* sym = work.back();
            work.pop_back();
            if (!seen.insert(sym).second)
                continue;
            if (primaryOutputs_.contains(sym))
                return true;
            auto it = readers_.find(sym);
            if (it == readers_.end())
                continue;
            for (const auto id : it->second) {
                for (const auto& t : recs_[id].targets)
                    work.push_back(t.dst.sym);
            }
        }
        return false;
    }

    std::unordered_map<const ValueSymbol*, std::vector<size_t>> readers_;
    std::unordered_map<const ValueSymbol*, std::vector<int>> wireReaders_;

    bool isSyncHead(int flop, const Rec& rec) {
        if (wireReaders_.empty()) {
            for (const auto& r : recs_) {
                if (r.kind != RecKind::FlopD || !r.controls.empty() || !r.rhs || classifyRhs(*r.rhs) != RecKind::Wire)
                    continue;
                for (const auto& part : r.sources)
                    wireReaders_[part.src.sym].push_back(r.flop);
            }
        }
        ensureReaders();
        std::vector<const ValueSymbol*> work;
        for (const auto& t : rec.targets)
            work.push_back(t.dst.sym);
        std::unordered_set<const ValueSymbol*> seen;
        while (!work.empty() && seen.size() < 16) {
            const auto* sym = work.back();
            work.pop_back();
            if (!seen.insert(sym).second)
                continue;
            if (auto it = wireReaders_.find(sym); it != wireReaders_.end()) {
                for (const int h : it->second) {
                    if (h != flop && sameKey(clockKey(h), clockKey(flop)) && sameKey(resetKey(h), resetKey(flop)))
                        return true;
                }
            }
            if (auto it = readers_.find(sym); it != readers_.end()) {
                for (const auto id : it->second) {
                    if (recs_[id].kind == RecKind::Wire)
                        for (const auto& t : recs_[id].targets)
                            work.push_back(t.dst.sym);
                }
            }
        }
        return false;
    }

    void checkResetCrossings() {
        // Non-reset flops counted per instance scope and clock.
        std::map<std::pair<std::string, Key>, std::pair<int, int>> census; // (reset flops, non-reset flops)
        for (size_t i = 0; i < flops_.size(); ++i) {
            auto& c = census[{flops_[i].scope, keyOf(facts_[i].clock)}];
            (flops_[i].asyncs.empty() && !flops_[i].sync ? c.second : c.first)++;
        }
        for (size_t i = 0; i < flops_.size(); ++i) {
            const auto& f = flops_[i];
            const auto& facts = facts_[i];
            if (facts.syncStage || f.asyncs.size() > 1)
                continue;
            const bool noReset = f.asyncs.empty();
            if (noReset) {
                const auto& c = census[{f.scope, keyOf(facts.clock)}];
                if (f.sync || c.second != 1 || c.first < 1 || !reachesOutput(f))
                    continue;
            }
            std::set<Key> destGroups;
            if (!noReset) {
                if (facts.resets[0].kind == RootKind::Const)
                    continue;
                destGroups = resetGroups(facts.resets[0]);
            }
            for (const auto id : f.recs) {
                const auto& rec = recs_[id];
                // A synchronizer head (next stage copies it on the same clock
                // and reset) resolves metastability itself.
                if (rec.controls.empty() && rec.rhs && classifyRhs(*rec.rhs) == RecKind::Wire &&
                    isSyncHead(static_cast<int>(i), rec))
                    continue;
                std::map<int, std::set<const ValueSymbol*>> srcs;
                sourceFlops(rec.sources, srcs);
                if (srcs.empty())
                    continue;
                std::map<int, std::set<const ValueSymbol*>> qual;
                std::set<Key> qualRoots;
                sourceFlops(rec.controls, qual, &qualRoots);
                std::map<Key, std::set<const ValueSymbol*>> crossing;
                for (const auto& [g, syms] : srcs) {
                    if (g == static_cast<int>(i) || flops_[g].asyncs.size() != 1)
                        continue;
                    const Root& gr = facts_[g].resets[0];
                    if (gr.kind == RootKind::Const || !sameDomain(static_cast<int>(i), g))
                        continue;
                    const Key srcGroup = resetGroup(gr);
                    if (!noReset && std::any_of(destGroups.begin(), destGroups.end(),
                                                [&](const Key& dg) { return resetCovers(dg, srcGroup); }))
                        continue;
                    // Qualified capture: the load enable comes from the source
                    // reset domain (or the source reset itself).
                    bool qualified = false;
                    for (const auto& [q, qsyms] : qual) {
                        if (flops_[q].asyncs.size() == 1 && facts_[q].resets[0].kind != RootKind::Const &&
                            resetGroup(facts_[q].resets[0]) == srcGroup)
                            qualified = true;
                        // Handshake: the enable comes through a synchronizer.
                        for (const auto* qs : qsyms)
                            qualified = qualified || syncDepth({qs, 0}) >= 2;
                    }
                    for (const auto& k : qualRoots) {
                        const Root qr = trace({static_cast<const ValueSymbol*>(k.p), k.a});
                        if (qr.kind != RootKind::Logic && resetGroup(qr) == srcGroup)
                            qualified = true;
                    }
                    if (qualified)
                        continue;
                    crossing[srcGroup].insert(syms.begin(), syms.end());
                }
                for (const auto& [group, syms] : crossing) {
                    const auto* any = *syms.begin();
                    const std::string dst(rec.targets.front().dst.sym->name);
                    const Root& srcReset = [&]() -> const Root& {
                        for (const auto& [g, s] : srcs) {
                            if (s.contains(any) && flops_[g].asyncs.size() == 1)
                                return facts_[g].resets[0];
                        }
                        return facts_[i].clock;
                    }();
                    report(
                        "reset-domain-crossing",
                        fmt::format("{}:{}", static_cast<const void*>(rec.targets.front().dst.sym), keyString(group)),
                        rec.scope, dst, rec.loc,
                        fmt::format("'{}' ({}) captures '{}' from the domain of reset {} without isolation; "
                                    "asserting that reset alone can corrupt '{}'",
                                    dst, noReset ? "no reset" : "different reset", std::string(any->name),
                                    describe(srcReset), dst));
                    if (syms.size() > 1 && classifyRhs(*rec.rhs) != RecKind::Wire) {
                        std::string list;
                        for (const auto* s : syms)
                            list += (list.empty() ? "" : ", ") + std::string(s->name);
                        report("reset-crossing-converge",
                               fmt::format("{}:{}", static_cast<const void*>(rec.targets.front().dst.sym),
                                           keyString(group)),
                               rec.scope, dst, rec.loc,
                               fmt::format("reset-domain crossings from {} converge in logic before '{}'", list, dst));
                    }
                }
            }
        }
    }

    void checkInitializers() {
        std::unordered_map<const ValueSymbol*, int> flopOf;
        for (size_t i = 0; i < flops_.size(); ++i) {
            for (const auto* t : flops_[i].funcTargets)
                flopOf[t] = static_cast<int>(i);
        }
        for (const auto& [sym, scope] : initialized_) {
            auto it = flopOf.find(sym);
            if (it == flopOf.end())
                continue;
            const auto& f = flops_[it->second];
            if (!f.asyncs.empty() || f.sync)
                continue;
            const std::string name(sym->name);
            report("flop-init-value", locKey(sym->location), scope, name, sym->location,
                   fmt::format("flop '{}' relies on a declaration initializer instead of a reset; synthesis ignores "
                               "the initial value",
                               name));
        }
    }
};

} // namespace

std::vector<Issue> collectResetClockLintIssues(slang::ast::Compilation& compilation, const std::string& top) {
    std::vector<Issue> issues;
    for (const auto* instance : compilation.getRoot().topInstances) {
        if (instance && (top.empty() || instance->name == top)) {
            ResetClockLinter linter;
            auto found = linter.run(*instance);
            issues.insert(issues.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
        }
    }
    std::stable_sort(issues.begin(), issues.end(), [](const Issue& a, const Issue& b) {
        return std::tie(a.ruleId, a.port.instancePath, a.port.portName) <
               std::tie(b.ruleId, b.port.instancePath, b.port.portName);
    });
    return issues;
}

} // namespace connect
