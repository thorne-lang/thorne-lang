#ifndef MONOMORPHIZER_HPP
#define MONOMORPHIZER_HPP

#include <string>
#include <utility>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include "ast.hpp"
#include "diagnostics.hpp"

namespace lang {

class Monomorphizer {
private:
    DiagnosticEngine& diagnostics;

    using TypeSubst = std::unordered_map<std::string, ast::Type>;
    using ConstSubst = std::unordered_map<std::string, int64_t>;

    std::unordered_map<std::string, const ast::StructDecl*> struct_templates;
    std::unordered_map<std::string, const ast::FuncDecl*> func_templates;
    std::vector<const ast::FuncDecl*> extend_templates;

    std::unordered_set<std::string> instantiated_structs;
    std::unordered_set<std::string> instantiated_funcs;
    std::unordered_map<std::string, std::pair<std::string, std::vector<ast::Type>>> struct_instantiations;
    std::unordered_map<std::string, ast::Type> func_return_types;

    std::vector<ast::UseDecl> active_uses;
    std::string current_namespace;
    std::unordered_set<std::string> known_enums;

    std::vector<ast::StructDecl> generated_structs;
    std::vector<ast::FuncDecl> generated_funcs;

    std::unordered_map<std::string, ast::Type> var_types;
    std::unordered_map<std::string, std::unordered_map<std::string, ast::Type>> struct_fields;

    ast::Type subst_type(const ast::Type& t, const TypeSubst& tsub, const ConstSubst& csub);
    ast::BlockStmt clone_block(const ast::BlockStmt& blk, const TypeSubst& tsub, const ConstSubst& csub);
    std::unique_ptr<ast::Stmt> clone_stmt(const ast::Stmt& stmt, const TypeSubst& tsub, const ConstSubst& csub);
    std::unique_ptr<ast::Expr> clone_expr(const ast::Expr& expr, const TypeSubst& tsub, const ConstSubst& csub);

    std::string instantiate_struct(const std::string& base_name, const std::vector<ast::Type>& type_args, SourceLocation loc);
    std::string instantiate_func(const std::string& base_name, const std::vector<ast::Type>& type_args, SourceLocation loc);
    void ensure_method_on_type(const ast::Type& receiver_t, const std::string& method_name);

    void infer_type_args(const ast::Type& param_t, const ast::Type& arg_t, TypeSubst& inferred);
    ast::Type guess_expr_type(const ast::Expr& expr);

    void rewrite_type(ast::Type& t, SourceLocation loc);
    void rewrite_block(ast::BlockStmt& blk);
    void rewrite_stmt(ast::Stmt& stmt);
    void rewrite_expr(ast::Expr& expr);

public:
    explicit Monomorphizer(DiagnosticEngine& diagnostics) : diagnostics(diagnostics) {}
    void run(ast::Program& program, const std::vector<const ast::Program*>& imports);
};

}

#endif
