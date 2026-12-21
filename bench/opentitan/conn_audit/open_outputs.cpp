// Audit the syntax at the instantiation site independently of svlens's issue generation.
#include <slang/ast/ASTVisitor.h>
#include <slang/ast/Compilation.h>
#include <slang/driver/Driver.h>
#include <slang/syntax/AllSyntax.h>

#include <iostream>
#include <unordered_set>

using namespace slang;

struct OpenOutputs : ast::ASTVisitor<OpenOutputs, false, false> {
    const SourceManager& sources;

    explicit OpenOutputs(const SourceManager& sources) : sources(sources) {}

    void handle(const ast::InstanceSymbol& instance) {
        const auto* node = instance.getSyntax();
        if (node && node->kind == syntax::SyntaxKind::HierarchicalInstance) {
            std::unordered_set<std::string_view> outputs;
            for (const auto* port : instance.body.getPortList()) {
                if (port->kind == ast::SymbolKind::Port &&
                    port->as<ast::PortSymbol>().direction == ast::ArgumentDirection::Out)
                    outputs.insert(port->name);
            }
            for (const auto* connection : node->as<syntax::HierarchicalInstanceSyntax>().connections) {
                if (connection->kind != syntax::SyntaxKind::NamedPortConnection)
                    continue;
                const auto& named = connection->as<syntax::NamedPortConnectionSyntax>();
                // ".port" connects implicitly. Only ".port()" is an explicit open.
                if (!named.openParen || !named.closeParen || named.expr || !outputs.contains(named.name.valueText()))
                    continue;
                const auto loc = named.name.location();
                std::cout << instance.getHierarchicalPath() << '.' << named.name.valueText() << '\t'
                          << sources.getFileName(loc) << '\t' << sources.getLineNumber(loc) << '\n';
            }
        }
        visitDefault(instance);
    }
};

int main(int argc, char** argv) {
    driver::Driver driver;
    driver.addStandardArgs();
    if (!driver.parseCommandLine(argc, argv) || !driver.processOptions() || !driver.parseAllSources())
        return 1;
    auto compilation = driver.createCompilation();
    const auto& root = compilation->getRoot();
    for (const auto& diagnostic : compilation->getAllDiagnostics()) {
        if (diagnostic.isError()) {
            std::cerr << "Elaboration failed. Check the filelist with slang.\n";
            return 1;
        }
    }
    OpenOutputs audit(driver.sourceManager);
    root.visit(audit);
}
