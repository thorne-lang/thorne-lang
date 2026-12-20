#ifndef DRIVER_HPP
#define DRIVER_HPP

#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>

#include "ast.hpp"
#include "diagnostics.hpp"

namespace llvm { class TargetMachine; }

namespace lang {

struct BuildOptions {
    std::vector<std::filesystem::path> input_files;
    
    std::vector<std::filesystem::path> search_paths; // global/std modules
    std::filesystem::path output_path;

    std::vector<std::string> lib_paths; // -L<dir>
    std::vector<std::string> libs;      // -l<lib>

    bool emit_llvm = false;
    bool optimize = true;
    bool verbose = false;
};

class Driver {
private:
    DiagnosticEngine& diagnostics;
    llvm::LLVMContext context;

    struct ModuleUnit {
        std::filesystem::path canonical_path;
        ast::Program ast;
        std::vector<std::string> direct_deps;
    };

    std::filesystem::path resolve_load_path(
        const ast::LoadDecl& load,
        const std::filesystem::path& from_file,
        const std::vector<std::filesystem::path>& search_paths
    );

    bool load_module_recursive(
        const std::filesystem::path& file_path,
        SourceLocation load_loc,
        const std::vector<std::filesystem::path>& search_paths,
        std::unordered_map<std::string, ModuleUnit>& modules,
        std::unordered_set<std::string>& visiting,
        std::vector<std::string>& topo_order
    );

    static std::vector<const ast::Program*> collect_imports(
        const ModuleUnit& unit, const std::unordered_map<std::string, ModuleUnit>& modules,
        const std::vector<std::string>& topo_order);
    bool emit_object_file(llvm::Module& module, llvm::TargetMachine& target_machine, const std::filesystem::path& obj_path, bool optimize);
    bool link_executable(const std::filesystem::path& obj_path, const BuildOptions& options,  std::string& used_linker);

public:
    explicit Driver(DiagnosticEngine& diagnostics) : diagnostics(diagnostics) {}    

    bool build(const BuildOptions& options);

    // LSP Server
    struct CompletionSymbol {
        std::string label;
        std::string detail;
        std::string insert_text;
        int kind; // 2=Method, 3=Function, 5=Field, 6=Variable, 13=Enum, 20=EnumMember, 22=Struct
    };

    bool check_buffer(
        const std::filesystem::path& file_path,
        const std::string& source_text,
        const std::vector<std::filesystem::path>& search_paths = {}
    );
    std::vector<CompletionSymbol> get_completions(
        const std::filesystem::path& file_path,
        const std::string& source_text,
        int line,
        int character
    );
};

}

#endif
