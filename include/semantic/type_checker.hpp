#ifndef TYPE_CHECKER_HPP
#define TYPE_CHECKER_HPP

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

#include "ast.hpp"
#include "diagnostics.hpp"
#include "semantic/symbol_table.hpp"

namespace lang {

class TypeChecker {
private:
    DiagnosticEngine& diagnostics;
    SymbolTable symbols;

    std::string current_namespace;
    std::vector<std::vector<ast::UseDecl>> use_scopes;

    ast::Type current_return_type = nullptr;
    
    std::size_t loop_depth = 0;

    void error(SourceLocation loc, std::string message) const;

    // --- Type Helpers ---
    //   ast::same_type - for type checking
    bool is_numeric(const ast::Type& type) const;
    bool is_integer(const ast::Type& type) const;
    bool is_float(const ast::Type& type) const;
    bool is_bool(const ast::Type& type) const;
    bool is_assignable(const ast::Type& type, const ast::Type& value) const;
    std::string type_name(const ast::Type& type) const;

    // --- Declarations & Statements ---
    void declare_func(const ast::FuncDecl& func);
    void declare_enum(const ast::EnumDecl& ed);

    void check_func_decl(ast::FuncDecl& func);
    void check_var_decl(ast::VarDecl& decl);
    void check_struct_decl(const ast::StructDecl& decl);
    void check_block(ast::BlockStmt& block, bool create_scope = true);
    void check_stmt(ast::Stmt& stmt);
    void check_assign(ast::AssignStmt& stmt);
    void check_return(ast::ReturnStmt& stmt);
    void check_if(ast::IfStmt& stmt);
    void check_while(ast::WhileStmt& stmt);
    void check_for(ast::ForStmt& stmt);
    void check_loop(ast::LoopStmt& stmt);
    void check_switch(ast::SwitchStmt& stmt);

    // --- Struct & Composite Helpers ---
    bool is_valid_type(const ast::Type& type, SourceLocation loc);
    bool is_lvalue(const ast::Expr& expr) const;
    bool is_mutable_lvalue(const ast::Expr& expr) const;
    void check_ref_argument(ast::Expr& arg, const ast::Type& type, bool is_const);
    ast::Type check_array_literal(ast::ArrayLiteralExpr& expr, ast::Type expected_type);
    ast::Type check_index(ast::IndexExpr& expr);
    ast::Type check_struct_init(ast::StructInitExpr& expr);
    ast::Type check_member(ast::MemberExpr& expr);

    // --- Expressions ---
    ast::Type check_expr(ast::Expr& expr, const ast::Type& expected = nullptr);
    ast::Type check_literal(ast::LiteralExpr& expr, const ast::Type& expected);
    ast::Type check_var(ast::VarExpr& expr);
    ast::Type check_unary(ast::UnaryExpr& expr, const ast::Type& expected);
    ast::Type check_binary(ast::BinaryExpr& expr);
    ast::Type check_call(ast::CallExpr& expr);
    ast::Type check_cast(ast::CastExpr& expr);
    ast::Type check_sizeof(ast::SizeofExpr& expr);
public:
    explicit TypeChecker(DiagnosticEngine& diagnostics) 
        : diagnostics(diagnostics) {}
    
    void check(ast::Program& program, const std::vector<const ast::Program*>& imports = {});
};

}
#endif
