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

#include "diagnostics.hpp"
#include "ast.hpp"

namespace lang {

class Codegen {
private:
    llvm::LLVMContext& context;
    DiagnosticEngine& diagnostics;
    std::unique_ptr<llvm::Module> module;
    llvm::IRBuilder<> builder;

    struct FuncMeta {
        std::string mangled_name;
        std::vector<bool> ref_params;
        std::vector<const ast::Expr*> default_inits;
        bool const_receiver = false;
        llvm::Type* sret_type = nullptr; // Non-null when extern "C" returns struct > 8 bytes on Win64
    };

    struct VarSlot {
        llvm::AllocaInst* alloca = nullptr;
        llvm::Type* type = nullptr;
        bool is_ref = false;
        llvm::Type* pointee_type = nullptr; // Underlying type when is_ref == true
    };

    std::vector<std::unordered_map<std::string, VarSlot>> locals;

    std::unordered_map<std::string, std::unordered_map<std::string, int64_t>> enum_values;
    std::unordered_map<std::string, llvm::GlobalVariable*> globals;
    std::unordered_map<std::string, llvm::StructType*> struct_types;
    std::unordered_map<std::string, std::unordered_map<std::string, unsigned>> struct_field_indices;
    
    std::unordered_map<std::string, FuncMeta> funcs;
    std::vector<std::string> scope_path;
    std::vector<std::pair<llvm::BasicBlock*, llvm::BasicBlock*>> loop_stack; // {continue_bb, break_bb}

    llvm::Value* current_sret_ptr = nullptr;

    // --- Scope & Type Helpers ---
    void enter_scope();
    void exit_scope();
    VarSlot* lookup_local(const std::string& name);
    llvm::Type* to_llvm_type(const ast::Type& type);
    llvm::AllocaInst* create_entry_alloca(llvm::Function* func, const std::string& name, llvm::Type* type);
    llvm::Value* get_lvalue_ptr(const ast::Expr& expr);
    llvm::Value* coerce_value(llvm::Value* value, llvm::Type* type, SourceLocation loc);
    llvm::Value* checked_array_element(llvm::Value* array, llvm::Value* index, const ast::Type& type);
    llvm::Value* gen_logical(const ast::BinaryExpr& expr, llvm::Value* lhs);
    llvm::Type* get_win64_sret_type(const ast::FuncDecl& func);

    // --- Declarations & Statements ---
    void declare_func(const ast::FuncDecl& func);
    void gen_func(const ast::FuncDecl& func);
    void gen_global(const ast::VarDecl& decl);
    void gen_var_decl(const ast::VarDecl& decl);
    void gen_block(const ast::BlockStmt& block, bool create_scope = true);
    void gen_stmt(const ast::Stmt& stmt);
    void gen_assign(const ast::AssignStmt& stmt);
    void gen_return(const ast::ReturnStmt& stmt);
    void gen_if(const ast::IfStmt& stmt);
    void gen_while(const ast::WhileStmt& stmt);
    void gen_for(const ast::ForStmt& stmt);
    void gen_loop(const ast::LoopStmt& stmt);
    void gen_switch(const ast::SwitchStmt& stmt);

    // --- Expressions ---
    llvm::Value* gen_expr(const ast::Expr& expr);
    llvm::Value* gen_expr_or_fallback(const ast::Expr& expr, llvm::Type* fallback_t);

    llvm::Value* gen_literal(const ast::LiteralExpr& expr);
    llvm::Value* gen_var(const ast::VarExpr& expr);
    llvm::Value* gen_unary(const ast::UnaryExpr& expr);
    llvm::Value* gen_binary(const ast::BinaryExpr& expr);
    llvm::Value* gen_call(const ast::CallExpr& expr);
    llvm::Value* gen_cast(const ast::CastExpr& expr);
    llvm::Value* gen_sizeof(const ast::SizeofExpr& expr);
    llvm::Value* gen_array_literal(const ast::ArrayLiteralExpr& expr);
    llvm::Value* gen_index(const ast::IndexExpr& expr);
    llvm::Value* gen_struct_init(const ast::StructInitExpr& expr);
    llvm::Value* gen_member(const ast::MemberExpr& expr);

public:
    explicit Codegen(llvm::LLVMContext& context, DiagnosticEngine& diagnostics, const std::string& module_name = "main_module")
        : context(context),
          diagnostics(diagnostics),
          module(std::make_unique<llvm::Module>(module_name, context)),
          builder(context) {}

    void generate(const ast::Program& program, const std::vector<const ast::Program*>& imports = {});
    llvm::Module& ir_module() { return *module; }
    void print_ir() const;
    bool write_ir_to_file(const std::string& filename) const;
    std::unique_ptr<llvm::Module> take_module() { return std::move(module); }
};

}

#endif
