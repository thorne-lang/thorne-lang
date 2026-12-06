#ifndef CODEGEN_HPP
#define CODEGEN_HPP

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Value.h>

#include "ast.hpp"

namespace lang {

class Codegen {
private:
    llvm::LLVMContext context;
    std::unique_ptr<llvm::Module> module;
    llvm::IRBuilder<> builder;

    struct VarSlot {
        llvm::AllocaInst* alloca = nullptr;
        llvm::Type* type = nullptr;
    };

    std::vector<std::unordered_map<std::string, VarSlot>> locals;
    std::unordered_map<std::string, llvm::GlobalVariable*> globals;
    std::vector<std::pair<llvm::BasicBlock*, llvm::BasicBlock*>> loop_stack; // {continue_bb, break_bb}

    // --- Scope & Type Helpers ---
    
    // --- Declarations & Statements ---

    // --- Expressions ---

public:
    explicit Codegen(const std::string& module_name = "main_module")
        : module(std::make_unique<llvm::Module>(module_name, context)),
          builder(context) {}

    void generate(const ast::Program& program);
    void print_ir() const;
    bool write_ir_to_file(const std::string& filename) const;
};

}

#endif