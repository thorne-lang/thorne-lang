#ifndef AST_HPP
#define AST_HPP

#include <vector>
#include <string>
#include <memory>
#include <variant>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <cassert>

#include "tokens.hpp"

namespace lang::ast {

// --- Types ---
enum class TypeKind {
    #define PRIMITIVE(tok, kind, kw) kind,
    THORNE_PRIMITIVES(PRIMITIVE)
    #undef PRIMITIVE

    Ref, 
    Ptr,
    
    Array,
    Custom,
    Func
};

struct TypeNode {
    TypeKind kind;
    std::string name;
    std::shared_ptr<const TypeNode> inner;                    // arrays, refs, ptrs
    std::vector<std::shared_ptr<const TypeNode>> param_types; // parameter types for Func
    std::vector<std::shared_ptr<const TypeNode>> type_args;   // generic type arguments: Vec<int, str>
    std::size_t array_size = 0;                               // fixed-size arrays: [T; N]
    std::string array_size_param;                             // generic array length param: [T; N] -> "N"
};
using Type = std::shared_ptr<const TypeNode>;

// Basic
inline Type make_type(TypeKind kind) {
    assert(kind != TypeKind::Array && kind != TypeKind::Custom &&
           kind != TypeKind::Ref && kind != TypeKind::Ptr && kind != TypeKind::Func);
    return std::make_shared<TypeNode>(TypeNode{.kind = kind});
}
// Pointers
inline Type make_ptr(Type inner) {
    assert(inner && "ptr inner type must be non-null");
    return std::make_shared<TypeNode>(TypeNode{.kind = TypeKind::Ptr, .inner = std::move(inner)});
}
// References
inline Type make_ref(Type inner) {
    assert(inner && "ref inner type must be non-null");
    return std::make_shared<TypeNode>(TypeNode{.kind = TypeKind::Ref, .inner = std::move(inner)});
}
// Arrays
inline Type make_array(Type inner, std::size_t size = 0, std::string size_param = {}) {
    assert(inner && "array element type must be non-null");
    return std::make_shared<TypeNode>(TypeNode{
        .kind = TypeKind::Array,
        .inner = std::move(inner),
        .array_size = size,
        .array_size_param = std::move(size_param)
    });
}
// Custom
inline Type make_custom(std::string name, std::vector<Type> type_args = {}) {
    assert(!name.empty() && "custom type name must be non-empty");
    return std::make_shared<TypeNode>(TypeNode{
        .kind = TypeKind::Custom,
        .name = std::move(name),
        .type_args = std::move(type_args)
    });
}
// Func
inline Type make_func(std::vector<Type> params, Type ret) {
    assert(ret && "func return type must be non-null");
    return std::make_shared<TypeNode>(TypeNode{
        .kind = TypeKind::Func,
        .inner = std::move(ret),
        .param_types = std::move(params)
    });
}

inline bool same_type(const Type& a, const Type& b) {
    if(a == b) return true;
    if(!a || !b) return false;
    if(a->kind != b->kind || a->name != b->name ||
        a->array_size != b->array_size || a->array_size_param != b->array_size_param) return false;
    if(a->param_types.size() != b->param_types.size()) return false;
    for(std::size_t i = 0; i < a->param_types.size(); ++i) {
        if(!same_type(a->param_types[i], b->param_types[i])) return false;
    }
    if(a->type_args.size() != b->type_args.size()) return false;
    for(std::size_t i = 0; i < a->type_args.size(); ++i) {
        if(!same_type(a->type_args[i], b->type_args[i])) return false;
    }
    return same_type(a->inner, b->inner);
}

inline std::string type_key(const Type& t) {
    if(!t) return "<null>";
    switch (t->kind) {
        #define PRIMITIVE(tok, kind, kw) case TypeKind::kind: return kw;
        THORNE_PRIMITIVES(PRIMITIVE)
        #undef PRIMITIVE

        case TypeKind::Ptr:    return "*" + type_key(t->inner);
        case TypeKind::Ref:    return "&" + type_key(t->inner);
        case TypeKind::Array: {
            std::string len_str = t->array_size_param.empty() ? std::to_string(t->array_size) : t->array_size_param;
            return "[" + type_key(t->inner) + "; " + len_str + "]";
        }
        case TypeKind::Custom: {
            if(t->type_args.empty()) return t->name;
            std::string s = t->name + "<";
            for(std::size_t i = 0; i < t->type_args.size(); ++i) {
                if(i > 0) s += ", ";
                s += type_key(t->type_args[i]);
            }
            return s + ">";
        }
        case TypeKind::Func: {
            std::string s = "func(";
            for(std::size_t i = 0; i < t->param_types.size(); ++i) {
                if(i > 0) s += ", ";
                s += type_key(t->param_types[i]);
            }
            return s + ")";
        }
    }
    return "<unknown>";
}

inline Type primitive_from_token(TokenType t) {
    switch (t) {
        #define PRIMITIVE(tok, kind, kw) case TokenType::tok: return make_type(TypeKind::kind);
        THORNE_PRIMITIVES(PRIMITIVE)
        #undef PRIMITIVE
        default: return nullptr;
    }
}

// --- Base Structs --- 
struct Expr { 
    Type type;
    SourceLocation loc{};
    virtual ~Expr() = default; 
};
struct Stmt {
    SourceLocation loc{};
    virtual ~Stmt() = default; 
};

// --- Expressions ---
struct LiteralExpr : Expr {
    using TypeValue = std::variant<int64_t, double, std::string, char, bool, std::nullptr_t>;
    TypeValue value;

    template <typename T>
    explicit LiteralExpr(T value) 
        : value(std::move(value)) {} 
};

struct VarExpr : Expr {
    std::string name;

    explicit VarExpr(std::string name) 
        : name(std::move(name)) {}
};

// (!x , -x , *x , &x, ++x, --x, x++, x--)
struct UnaryExpr : Expr {
    TokenType op;
    std::unique_ptr<Expr> operand;
    bool is_postfix = false;

    explicit UnaryExpr(TokenType op, std::unique_ptr<Expr> operand, bool is_postfix = false)
        : op(op), 
          operand(std::move(operand)),
          is_postfix(is_postfix) {}
};

struct BinaryExpr : Expr { 
    TokenType op;
    std::unique_ptr<Expr> left;
    std::unique_ptr<Expr> right;

    explicit BinaryExpr(TokenType op, std::unique_ptr<Expr> left, std::unique_ptr<Expr> right)
        : op(op), 
          left(std::move(left)), 
          right(std::move(right)) {}
};

struct CastExpr : Expr {
    Type target_type;
    std::unique_ptr<Expr> expr;

    explicit CastExpr(Type target_type, std::unique_ptr<Expr> expr)
        : target_type(std::move(target_type)),
          expr(std::move(expr)) {}
};

struct CallExpr : Expr {
    std::unique_ptr<Expr> callee;
    std::vector<std::unique_ptr<Expr>> args;
    std::vector<Type> type_args;
    // A grouped (*name)(arg) can be a dereferenced call or a named pointer cast.
    Type pointer_cast_hint;
    std::unique_ptr<CastExpr> resolved_cast;

    explicit CallExpr(std::unique_ptr<Expr> callee, std::vector<std::unique_ptr<Expr>> args,
                      std::vector<Type> type_args = {}) 
        : callee(std::move(callee)), 
          args(std::move(args)),
          type_args(std::move(type_args)) {}
};

// [1, 2, 3]
struct ArrayLiteralExpr : Expr {
    std::vector<std::unique_ptr<Expr>> elements;

    explicit ArrayLiteralExpr(std::vector<std::unique_ptr<Expr>> elements)
        : elements(std::move(elements)) {}
};

// arr[i]
struct IndexExpr : Expr {
    std::unique_ptr<Expr> target;
    std::unique_ptr<Expr> index;

    explicit IndexExpr(std::unique_ptr<Expr> target, std::unique_ptr<Expr> index)
        : target(std::move(target)),
          index(std::move(index)) {}
};

// Point { x: 10, y: 20 }
struct FieldInit {
    std::string name;
    std::unique_ptr<Expr> value;
    SourceLocation loc;
};

struct StructInitExpr : Expr {
    std::string struct_name;
    std::vector<FieldInit> fields;
    std::vector<Type> type_args;

    explicit StructInitExpr(std::string struct_name, std::vector<FieldInit> fields,
                            std::vector<Type> type_args = {})
        : struct_name(std::move(struct_name)),
          fields(std::move(fields)),
          type_args(std::move(type_args)) {}
};

// obj.member
struct MemberExpr : Expr {
    std::unique_ptr<Expr> object;
    std::string member;
    unsigned field_index = 0;
    bool is_pointer_access = false;

    explicit MemberExpr(std::unique_ptr<Expr> object, std::string member)
        : object(std::move(object)),
          member(std::move(member)) {}
};

struct SizeofExpr : Expr {
    Type target_type;
    explicit SizeofExpr(Type target_type)
        : target_type(std::move(target_type)) {}
};

// --- Statements ---
struct ExprStmt : Stmt {
    std::unique_ptr<Expr> expr;

    explicit ExprStmt(std::unique_ptr<Expr> expr) 
        : expr(std::move(expr)) {}
};

struct AssignStmt : Stmt {
    std::unique_ptr<Expr> target;
    std::unique_ptr<Expr> value;
    TokenType op = TokenType::Equal;

    explicit AssignStmt(std::unique_ptr<Expr> target, std::unique_ptr<Expr> value, TokenType op = TokenType::Equal)
        : target(std::move(target)),
          value(std::move(value)),
          op(op) {}
};

struct BlockStmt : Stmt {
    std::vector<std::unique_ptr<Stmt>> stmts;

    explicit BlockStmt(std::vector<std::unique_ptr<Stmt>> stmts) 
        : stmts(std::move(stmts)) {}
};

struct ReturnStmt : Stmt {
    std::unique_ptr<Expr> value; // nullptr if 'return;'

    explicit ReturnStmt(std::unique_ptr<Expr> value = nullptr)
        : value(std::move(value)) {}
};

struct IfStmt : Stmt {
    std::unique_ptr<Expr> cond;
    BlockStmt then_branch;
    std::unique_ptr<Stmt> else_branch;

    explicit IfStmt(std::unique_ptr<Expr> cond, BlockStmt then_branch, std::unique_ptr<Stmt> else_branch) 
        : cond(std::move(cond)), 
          then_branch(std::move(then_branch)), 
          else_branch(std::move(else_branch)) {}
};

struct LoopStmt : Stmt {
    BlockStmt body;

    explicit LoopStmt(BlockStmt body)
        : body(std::move(body)) {}
};

struct WhileStmt : Stmt {
    std::unique_ptr<Expr> cond;
    BlockStmt body;

    explicit WhileStmt(std::unique_ptr<Expr> cond, BlockStmt body) 
        : cond(std::move(cond)), 
          body(std::move(body)) {}
};

struct ForStmt : Stmt {
    std::string var_name;
    std::unique_ptr<Expr> start;
    std::unique_ptr<Expr> end;
    std::unique_ptr<Expr> step;
    BlockStmt body;

    explicit ForStmt(std::string var_name, std::unique_ptr<Expr> start, std::unique_ptr<Expr> end, std::unique_ptr<Expr> step, BlockStmt body) 
        : var_name(std::move(var_name)), 
          start(std::move(start)), 
          end(std::move(end)), 
          step(std::move(step)), 
          body(std::move(body)) {}
};

struct BreakStmt : Stmt {};
struct ContinueStmt : Stmt {};

struct SwitchCase {
    std::vector<std::unique_ptr<Expr>> patterns; // Empty when is_default == true
    BlockStmt body;
    bool is_default = false;
    SourceLocation loc;

    SwitchCase(std::vector<std::unique_ptr<Expr>> patterns, BlockStmt body, bool is_default = false, SourceLocation loc = {})
        : patterns(std::move(patterns)), body(std::move(body)), is_default(is_default), loc(loc) {}
};

struct SwitchStmt : Stmt {
    std::unique_ptr<Expr> target;
    std::vector<SwitchCase> cases;

    SwitchStmt(std::unique_ptr<Expr> target, std::vector<SwitchCase> cases)
        : target(std::move(target)), cases(std::move(cases)) {}
};

// --- Declarations ---
struct LoadDecl: Stmt {
    std::string target;
    bool is_global = false;

    explicit LoadDecl(std::string target, bool is_global = false)
        : target(std::move(target)),
          is_global(is_global) {}
};

struct UseDecl : Stmt {
    std::string path;
    std::string scope_ns; // "" at top-level

    explicit UseDecl(std::string path, std::string scope_ns = "")
        : path(std::move(path)), scope_ns(std::move(scope_ns)) {}
};


struct StructField {
    std::string name;
    Type type;
    SourceLocation loc;
};

struct StructDecl : Stmt {
    std::string name;
    std::vector<StructField> fields;
    std::vector<std::string> type_params;
    bool is_const = false;

    explicit StructDecl(std::string name, std::vector<StructField> fields,
                        std::vector<std::string> type_params = {}, bool is_const = false)
        : name(std::move(name)),
          fields(std::move(fields)),
          type_params(std::move(type_params)),
          is_const(is_const) {}
};

struct EnumVariant {
    std::string name;
    int64_t value = 0;
    bool has_value = false;
    SourceLocation loc;

    EnumVariant(std::string name, int64_t value, bool has_value = false, SourceLocation loc = {})
        : name(std::move(name)), value(value), has_value(has_value), loc(loc) {}
};

struct EnumDecl {
    std::string name;
    std::vector<EnumVariant> variants;
    SourceLocation loc;

    EnumDecl(std::string name, std::vector<EnumVariant> variants, SourceLocation loc = {})
        : name(std::move(name)), variants(std::move(variants)), loc(loc) {}
};


struct VarDecl : Stmt {
    std::string name;
    Type type;
    std::unique_ptr<Expr> init; // nullptr if declared without '='
    bool is_const = false;

    explicit VarDecl(std::string name, Type type, std::unique_ptr<Expr> init = nullptr, bool is_const = false)
        : name(std::move(name)), 
          type(std::move(type)), 
          init(std::move(init)), 
          is_const(is_const) {}
};
using Param = VarDecl;

struct FuncDecl : Stmt {
    std::string name;
    std::vector<Param> params;
    Type return_type;
    BlockStmt body;
    bool is_extern = false;
    bool is_variadic = false;
    bool is_export_c = false;
    std::vector<std::string> type_params;
    bool is_const = false;
    
    explicit FuncDecl(std::string name, std::vector<Param> params, Type return_type, BlockStmt body,
                      bool is_extern = false, bool is_variadic = false, bool is_export_c = false,
                      std::vector<std::string> type_params = {}, bool is_const = false)
        : name(std::move(name)),
          params(std::move(params)),
          return_type(std::move(return_type)),
          body(std::move(body)),
          is_extern(is_extern),
          is_variadic(is_variadic),
          is_export_c(is_export_c),
          type_params(std::move(type_params)),
          is_const(is_const) {}
};

// --- Program ---
struct Program {
    std::vector<LoadDecl> loads;
    std::vector<UseDecl> uses;
    std::vector<EnumDecl> enums;
    std::vector<StructDecl> structs;
    std::vector<VarDecl> globals;
    std::vector<FuncDecl> functions;
};

}
#endif
