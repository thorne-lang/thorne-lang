#include "semantic/type_checker.hpp"

#include <algorithm>
#include <variant>
#include <limits>
#include <utility>

using std::holds_alternative;
using std::vector;
using std::string;
using std::move;
using std::numeric_limits;

namespace lang {

namespace {
    string namespace_of(const string& full_name) {
        auto pos = full_name.rfind("::");
        return (pos == string::npos) ? "" : full_name.substr(0, pos);
    }

    template <typename LookupFn>
    auto resolve_in_ns(const string& current_ns,
                       const vector<vector<ast::UseDecl>>& use_scopes,
                       const string& name,
                       LookupFn lookup,
                       string* resolved_name = nullptr) -> decltype(lookup(name)) {
        if(!current_ns.empty()) {
            string ns = current_ns;
            while(true) {
                string candidate = ns + "::" + name;
                if(auto* sym = lookup(candidate)) {
                    if(resolved_name) *resolved_name = candidate;
                    return sym;
                }
                auto sep = ns.rfind("::");
                if(sep == string::npos) break;
                ns = ns.substr(0, sep);
            }
        }

        // Check active `use` declarations
        for(auto sit = use_scopes.rbegin(); sit != use_scopes.rend(); ++sit) {
            for(auto uit = sit->rbegin(); uit != sit->rend(); ++uit) {
                if(!uit->scope_ns.empty() &&
                   current_ns != uit->scope_ns &&
                   !current_ns.starts_with(uit->scope_ns + "::")) {
                    continue;
                }
                // Specific symbol
                if(uit->path == name || uit->path.ends_with("::" + name)) {
                    if(auto* sym = lookup(uit->path)) {
                        if(resolved_name) *resolved_name = uit->path;
                        return sym;
                    }
                }
                // Whole namespace
                string candidate = uit->path + "::" + name;
                if(auto* sym = lookup(candidate)) {
                    if(resolved_name) *resolved_name = candidate;
                    return sym;
                }
            }
        }

        if(auto* sym = lookup(name)) {
            if(resolved_name) *resolved_name = name;
            return sym;
        }
        return nullptr;
    }
}
void TypeChecker::check(ast::Program& program, const vector<const ast::Program*>& imports) {
    use_scopes.emplace_back(program.uses);

    // Register struct names (imported + local)
    for(const auto* imp : imports) {
        for(const auto& s : imp->structs) {
            if(!s.type_params.empty()) continue;
            StructSymbol sym;
            sym.name = s.name;
            sym.loc = s.loc;
            symbols.define_struct(s.name, move(sym));
        }
    }
    for(const auto& s : program.structs) {
        if(!s.type_params.empty()) continue;
        StructSymbol sym;
        sym.name = s.name;
        sym.loc = s.loc;
        if(!symbols.define_struct(s.name, move(sym))) {
            error(s.loc, "Redefinition of struct '" + s.name + "'");
        }
    }

    // Register enums (imported + local)
    for(const auto* imp : imports) {
        for(const auto& ed : imp->enums) {
            declare_enum(ed);
        }
    }
    for(const auto& ed : program.enums) {
        declare_enum(ed);
    }

    // Validate struct fields (imported + local)
    for(const auto* imp : imports) {
        for(const auto& s : imp->structs) {
            if(!s.type_params.empty()) continue;
            check_struct_decl(s);
        }
    }
    for(const auto& s : program.structs) {
        if(!s.type_params.empty()) continue;
        check_struct_decl(s);
    }

    // Register top-level funcs (imported + local)
    for(const auto* imp : imports) {
        for(const auto& func : imp->functions) {
            if(!func.type_params.empty()) continue;
            declare_func(func);
        }
    }
    for(const auto& func : program.functions) {
        if(!func.type_params.empty()) continue;
        declare_func(func);
    }

    // Register imported global vars (types only)
    for(const auto* imp : imports) {
        for(const auto& global : imp->globals) {
            if(global.type) {
                symbols.define_var(global.name, VarSymbol{global.type, global.is_const, global.loc});
            }
        }
    }

    // Local global vars
    for(auto& global : program.globals) {
        current_namespace = namespace_of(global.name);
        check_var_decl(global);
    }
    current_namespace.clear();

    // Local func bodies
    for(auto& func : program.functions) {
        if(!func.type_params.empty()) continue;
        check_func_decl(func);
    }

    use_scopes.pop_back();
}

void TypeChecker::error(SourceLocation loc, string message) const {
    diagnostics.report(
        Stage::Semantic,
        loc,
        move(message)
    );
}

// --- Type Helpers ---
bool TypeChecker::is_numeric(const ast::Type& type) const {
    return is_integer(type) || is_float(type);
}
bool TypeChecker::is_integer(const ast::Type& type) const {
    using enum ast::TypeKind;
    return type && (type->kind == Int8 || type->kind == Int16 
                 || type->kind == Int32 || type->kind == Int64);
}
bool TypeChecker::is_float(const ast::Type& type) const {
    using enum ast::TypeKind;
    return type && (type->kind == Float32 || type->kind == Float64);
}
bool TypeChecker::is_bool(const ast::Type& type) const {
    using enum ast::TypeKind;
    return type && (type->kind == Bool);
}
bool TypeChecker::is_assignable(const ast::Type& target, const ast::Type& value) const {
    if(!target || !value) return false;
    if(ast::same_type(target, value)) return true;

    using enum ast::TypeKind;
    auto int_rank = [](ast::TypeKind k) -> int {
        switch(k) {
            case Int8:  return 1;
            case Int16: return 2;
            case Int32: return 3;
            case Int64: return 4;
            default:    return 0;
        }
    };

    int tr = int_rank(target->kind);
    int vr = int_rank(value->kind);
    if(tr > 0 && vr > 0 && tr >= vr) return true;

    if(target->kind == Float64 && value->kind == Float32) return true;

    if(target->kind == Ptr && value->kind == Ptr) {
        if((target->inner && target->inner->kind == Void) ||
            (value->inner && value->inner->kind == Void)) {
            return true;
        }
    }

    return false;
}
string TypeChecker::type_name(const ast::Type& type) const {
    if(!type) return "<unknown>";
    
    using enum ast::TypeKind;
    switch(type->kind) {
        #define PRIMITIVE(tok, kind, kw) case ast::TypeKind::kind: return kw;
        THORNE_PRIMITIVES(PRIMITIVE)
        #undef PRIMITIVE

        case Ptr:       return "*" + type_name(type->inner);
        case Ref:       return "&" + type_name(type->inner);
        case Array:     return "[" + type_name(type->inner) + "; " + std::to_string(type->array_size) + "]";

        case Func: {
            string sig = "func(";
            for(std::size_t i = 0; i < type->param_types.size(); ++i) {
                if(i > 0) sig += ", ";
                sig += type_name(type->param_types[i]);
            }
            sig += ") " + type_name(type->inner);
            return sig;
        }

        case Custom:    return type->name;
    }

    return "<unknown>";
}

// --- Declarations & Statements ---
void TypeChecker::declare_func(const ast::FuncDecl& func) {
    string prev_ns = current_namespace;
    current_namespace = namespace_of(func.name);

    if(func.return_type) {
        is_valid_type(func.return_type, func.loc);
    }
    
    FuncSymbol symbol;
    symbol.return_type = func.return_type;
    symbol.is_variadic = func.is_variadic;
    symbol.is_extern = func.is_extern;
    symbol.is_const = func.is_const;
    symbol.loc = func.loc;

    bool saw_default = false;
    for(const auto& param : func.params) {
        if(!param.type) {
            error(param.loc, "Parameter '" + param.name + "' must have an explicit type");
        } else if(param.type->kind == ast::TypeKind::Void) {
            error(param.loc, "Function parameters cannot have type 'void'");
        } else {
            is_valid_type(param.type, param.loc);
        }
        if(param.init) {
            if(param.type && param.type->kind == ast::TypeKind::Ref) {
                error(param.loc, "Reference parameters cannot have default values");
            }
            saw_default = true;
        } else if(saw_default) {
            error(param.loc, "Non-default parameter '" + param.name + "' cannot follow default parameter");
        } else {
            symbol.required_params++;
        }
        symbol.param_types.push_back(param.type);
        symbol.param_const.push_back(param.is_const);
    }

    current_namespace = prev_ns;

    if(const FuncSymbol* existing = symbols.lookup_func(func.name)) {
        if(func.is_extern && existing->is_extern) {
            // Opaque pointers share a calling representation; source-level ownership
            // and names are not part of this duplicate external's ABI.
            auto abi_kind = [&](const ast::Type& type) {
                using enum ast::TypeKind;
                if(!type) return Void;
                switch(type->kind) {
                    case Ptr: case Str: case Ref: case Func: return Ptr;
                    case Char: return Int8;
                    case Custom: return symbols.lookup_enum(type->name) ? Int64 : Custom;
                    default: return type->kind;
                }
            };
            auto abi_matches = [&](const ast::Type& a, const ast::Type& b) {
                const auto kind = abi_kind(a);
                if(kind != abi_kind(b)) return false;
                return (kind != ast::TypeKind::Custom && kind != ast::TypeKind::Array) || ast::same_type(a, b);
            };
            if(!abi_matches(existing->return_type, symbol.return_type) ||
               existing->is_variadic != symbol.is_variadic ||
               existing->param_types.size() != symbol.param_types.size() ||
               !std::equal(existing->param_types.begin(), existing->param_types.end(),
                           symbol.param_types.begin(), abi_matches)) {
                error(func.loc, "Conflicting extern signatures for '" + func.name + "'");
            }
            return;
        }

        error(func.loc, "Redefinition of function '" + func.name + "'");
        return;
    }

    symbols.define_func(func.name, move(symbol));
}

void TypeChecker::declare_enum(const ast::EnumDecl& ed) {
    EnumSymbol sym;
    sym.name = ed.name;
    sym.loc = ed.loc;
    for(const auto& v : ed.variants) {
        if(!sym.variants.emplace(v.name, v.value).second) {
            error(v.loc, "Duplicate variant '" + v.name + "' in enum '" + ed.name + "'");
        }
    }
    if(!symbols.define_enum(ed.name, move(sym))) {
        error(ed.loc, "Redefinition of enum '" + ed.name + "'");
    }
}

void TypeChecker::check_func_decl(ast::FuncDecl& func) {
    if(func.is_extern) {
        for(const auto& param : func.params) {
            if(param.type) is_valid_type(param.type, param.loc);
        }
        return;
    }

    string prev_ns = current_namespace;
    current_namespace = namespace_of(func.name);

    symbols.enter_scope(true);
    use_scopes.emplace_back();
    ast::Type prev_return = current_return_type;
    const auto prev_loop_depth = loop_depth;
    current_return_type = func.return_type;
    loop_depth = 0;

    for(auto& param: func.params) {
        if(param.init && param.type) {
            ast::Type init_type = check_expr(*param.init, param.type);
            if(init_type && !is_assignable(param.type, init_type)) {
                error(param.loc, "Default value of type '" + type_name(init_type) + 
                                 "' cannot be assigned to parameter '" + param.name + 
                                 "' of type '" + type_name(param.type) + "'");
            }
        }
        if(!symbols.define_var(param.name, VarSymbol{param.type, param.is_const, param.loc})) {
            error(param.loc, "Duplicate parameter name '" + param.name + "'");
        }
    }

    check_block(func.body, false);

    current_return_type = prev_return;
    loop_depth = prev_loop_depth;
    use_scopes.pop_back();
    symbols.exit_scope();

    if(func.name == "main") {
        auto is_str_ptr = [](const ast::Type& t) {
            return t && t->kind == ast::TypeKind::Ptr &&
                   t->inner && t->inner->kind == ast::TypeKind::Str;
        };

        bool ok = func.params.empty() ||
                  (func.params.size() == 1 && is_str_ptr(func.params[0].type)) ||
                  (func.params.size() == 2 && is_integer(func.params[0].type) && is_str_ptr(func.params[1].type));
        if(!ok) {
            error(func.loc, "'main' must take (), (*str argv), or (int argc, *str argv)");
        }
    }

    current_namespace = prev_ns;
}

void TypeChecker::check_var_decl(ast::VarDecl& decl) {
    if(decl.type && !is_valid_type(decl.type, decl.loc)) {
        return;
    }

    if(decl.type && decl.type->kind == ast::TypeKind::Void) {
        error(decl.loc, "Variable '" + decl.name + "' cannot have type 'void'");
    }

    if(!decl.type && !decl.init) {
        error(decl.loc, "Cannot infer type of '" + decl.name + "' without an initializer");
        return;
    }

    if(decl.is_const && !decl.init) {
        error(decl.loc, "Constant '" + decl.name + "' must be initialized");
    }

    // Special handling for reference variables `let &int r = x;`
    if(decl.type && decl.type->kind == ast::TypeKind::Ref) {
        if(symbols.at_global_scope()) {
            error(decl.loc, "Global references are not supported");
        }
        if(!decl.init) {
            error(decl.loc, "Reference variable '" + decl.name + "' must be initialized");
        } else {
            check_ref_argument(*decl.init, decl.type->inner, decl.is_const);
        }

        if(!symbols.define_var(decl.name, VarSymbol{decl.type, decl.is_const, decl.loc})) {
            error(decl.loc, "Redefinition of variable '" + decl.name + "' in the same scope");
        }
        return;
    }

    if(decl.init) {
        ast::Type init_type = check_expr(*decl.init, decl.type);
        if(!decl.type) {
            decl.type = init_type;
        } else if(init_type && !is_assignable(decl.type, init_type)) {
            error(decl.loc, "Cannot initialize variable '" + decl.name + "' of type '" +
                            type_name(decl.type) + "' with '" + type_name(init_type) + "'");
        }
    }

    if(!symbols.define_var(decl.name, VarSymbol{decl.type, decl.is_const, decl.loc})) {
        error(decl.loc, "Redefinition of variable '" + decl.name + "' in the same scope");
    }
}
void TypeChecker::check_block(ast::BlockStmt& block, bool create_scope) {
    if(create_scope) {
        symbols.enter_scope();
        use_scopes.emplace_back();
    }
    for(auto& stmt: block.stmts) {
        if(stmt) check_stmt(*stmt);
    }
    if(create_scope) {
        use_scopes.pop_back();
        symbols.exit_scope();
    }
}
void TypeChecker::check_stmt(ast::Stmt& stmt) {
    if(auto* var_decl = dynamic_cast<ast::VarDecl*>(&stmt)) return check_var_decl(*var_decl);
    if(auto* func_decl = dynamic_cast<ast::FuncDecl*>(&stmt)) {
        declare_func(*func_decl);
        return check_func_decl(*func_decl);
    }

    if(auto* ud = dynamic_cast<ast::UseDecl*>(&stmt)) {
        if(!use_scopes.empty()) {
            use_scopes.back().push_back(*ud);
        }
        return;
    }

    if(auto* block = dynamic_cast<ast::BlockStmt*>(&stmt))      return check_block(*block, true);
    if(auto* assign = dynamic_cast<ast::AssignStmt*>(&stmt))    return check_assign(*assign);
    if(auto* ret = dynamic_cast<ast::ReturnStmt*>(&stmt))       return check_return(*ret);
    if(auto* if_stmt = dynamic_cast<ast::IfStmt*>(&stmt))       return check_if(*if_stmt);
    if(auto* sw_stmt = dynamic_cast<ast::SwitchStmt*>(&stmt))   return check_switch(*sw_stmt);
    if(auto* while_stmt = dynamic_cast<ast::WhileStmt*>(&stmt)) return check_while(*while_stmt);
    if(auto* for_stmt = dynamic_cast<ast::ForStmt*>(&stmt))     return check_for(*for_stmt);
    if(auto* loop_stmt = dynamic_cast<ast::LoopStmt*>(&stmt))   return check_loop(*loop_stmt);
    if(auto* expr_stmt = dynamic_cast<ast::ExprStmt*>(&stmt)) {
        if(expr_stmt->expr) check_expr(*expr_stmt->expr);
        return;
    }
    if(dynamic_cast<ast::BreakStmt*>(&stmt) || dynamic_cast<ast::ContinueStmt*>(&stmt)) {
        if(loop_depth == 0) {
            error(stmt.loc, "'break' or 'continue' used outside of a loop");
        }
        return;
    }
}
void TypeChecker::check_assign(ast::AssignStmt& stmt) {
    if(!stmt.target || !stmt.value) return;

    ast::Type target_type = check_expr(*stmt.target);
    if(!target_type) return;
    if(!is_mutable_lvalue(*stmt.target)) {
        error(stmt.target->loc, "Assignment requires a mutable lvalue");
        return;
    }
    ast::Type value_type = check_expr(*stmt.value, target_type);

    if(target_type && value_type) {
        if(stmt.op == TokenType::Equal) {
            if(!is_assignable(target_type, value_type)) {
                error(stmt.loc, "Cannot assign '" + type_name(value_type) + "' to '" + type_name(target_type) + "'");
            }
        } else if(stmt.op == TokenType::PercentEqual) {
            if(!is_integer(target_type) || !is_assignable(target_type, value_type)) {
                error(stmt.loc, "Operator '%=' requires matching integer operands");
            }
        } else {
            if(!is_numeric(target_type) || !is_assignable(target_type, value_type)) {
                error(stmt.loc, "Compound assignment requires numeric operands of matching types");
            }
        }
    }
}
void TypeChecker::check_return(ast::ReturnStmt& stmt) {
    if(!current_return_type) {
        error(stmt.loc, "'return' outside of function");
        return;
    }

    if(current_return_type->kind == ast::TypeKind::Void) {
        if(stmt.value) {
            error(stmt.loc, "Void function cannot return a value");
        }
        return;
    }

    if(!stmt.value) {
        error(stmt.loc, "Non-void function must return a value of type '" + type_name(current_return_type) + "'");
        return;
    }

    ast::Type value_type = check_expr(*stmt.value, current_return_type);
    if(value_type && !is_assignable(current_return_type, value_type)) {
        error(stmt.loc, "Return type mismatch: expected '" + type_name(current_return_type) +
                        "', got '" + type_name(value_type) + "'");
    }
}
void TypeChecker::check_if(ast::IfStmt& stmt) {
    ast::Type cond_type = check_expr(*stmt.cond);
    if(cond_type && !is_bool(cond_type)) {
        error(stmt.cond->loc, "'if' condition must be 'bool', got '" + type_name(cond_type) + "'");
    }
    check_block(stmt.then_branch, true);
    if(stmt.else_branch) check_stmt(*stmt.else_branch);
}
void TypeChecker::check_while(ast::WhileStmt& stmt) {
    ast::Type cond_type = check_expr(*stmt.cond);
    if(cond_type && !is_bool(cond_type)) {
        error(stmt.cond->loc, "'while' condition must be 'bool', got '" + type_name(cond_type) + "'");
    }
    loop_depth++;
    check_block(stmt.body, true);
    loop_depth--;
}
void TypeChecker::check_for(ast::ForStmt& stmt) {
    ast::Type start_type = check_expr(*stmt.start);
    ast::Type end_type = check_expr(*stmt.end);
    ast::Type step_type = check_expr(*stmt.step);

    if((start_type && !is_integer(start_type)) ||
        (end_type && !is_integer(end_type)) ||
        (step_type && !is_integer(step_type))) {
        error(stmt.loc, "'for' range bounds and step must be integers");
    }

    symbols.enter_scope();
    symbols.define_var(stmt.var_name, VarSymbol{ast::make_type(ast::TypeKind::Int64), true, stmt.loc});
    loop_depth++;
    check_block(stmt.body, false);
    loop_depth--;
    symbols.exit_scope();
}
void TypeChecker::check_loop(ast::LoopStmt& stmt) {
    loop_depth++;
    check_block(stmt.body, true);
    loop_depth--;
}

void TypeChecker::check_switch(ast::SwitchStmt& stmt) {
    ast::Type target_t = check_expr(*stmt.target);
    if(!target_t) return;

    bool is_enum = (target_t->kind == ast::TypeKind::Custom && symbols.lookup_enum(target_t->name) != nullptr);
    bool is_switchable = is_enum || is_integer(target_t) ||
                         target_t->kind == ast::TypeKind::Char ||
                         target_t->kind == ast::TypeKind::Bool;
    if(!is_switchable) {
        error(stmt.target->loc, "Cannot switch on type '" + type_name(target_t) + "'");
        return;
    }

    bool seen_default = false;
    for(auto& c : stmt.cases) {
        if(c.is_default) {
            if(seen_default) {
                error(c.loc, "Multiple 'default' branches in switch statement");
            }
            seen_default = true;
        } else {
            for(auto& pat : c.patterns) {
                ast::Type pat_t = check_expr(*pat, target_t);
                if(pat_t && !ast::same_type(target_t, pat_t)) {
                    error(pat->loc, "Case pattern type '" + type_name(pat_t) +
                                    "' does not match switch target type '" + type_name(target_t) + "'");
                }
            }
        }
        check_block(c.body, true);
    }
}

// --- Struct & Composite Helpers ---
void TypeChecker::check_struct_decl(const ast::StructDecl& decl) {
    string prev_ns = current_namespace;
    current_namespace = namespace_of(decl.name);
    
    StructSymbol updated;
    updated.name = decl.name;
    updated.loc = decl.loc;

    unsigned idx = 0;
    for(const auto& field : decl.fields) {
        if(!is_valid_type(field.type, field.loc)) continue;
        if(field.type->kind == ast::TypeKind::Void) {
            error(field.loc, "Struct field '" + field.name + "' cannot have type 'void'");
            continue;
        }
        if(field.type->kind == ast::TypeKind::Custom && field.type->name == decl.name) {
            error(field.loc, "Struct '" + decl.name + "' cannot contain itself by value (use '*" + decl.name + "')");
            continue;
        }
        if(updated.fields.contains(field.name)) {
            error(field.loc, "Duplicate field '" + field.name + "' in struct '" + decl.name + "'");
            continue;
        }
        updated.fields[field.name] = StructFieldInfo{field.type, idx++};
        updated.field_order.push_back(field.name);
    }

    if(auto* existing = const_cast<StructSymbol*>(symbols.lookup_struct(decl.name))) {
        *existing = move(updated);
    }

    current_namespace = prev_ns;
}

bool TypeChecker::is_valid_type(const ast::Type& type, SourceLocation loc) {
    if(!type) return false;
    if(type->kind == ast::TypeKind::Ptr || type->kind == ast::TypeKind::Ref) {
        if(type->kind == ast::TypeKind::Ref && type->inner && type->inner->kind == ast::TypeKind::Void) {
            error(loc, "Reference cannot have element type 'void'");
            return false;
        }
        return is_valid_type(type->inner, loc);
    }
    if(type->kind == ast::TypeKind::Array) {
        if(type->inner && type->inner->kind == ast::TypeKind::Void) {
            error(loc, "Array cannot have element type 'void'");
            return false;
        }
        if(type->array_size == 0 || type->array_size > static_cast<uint64_t>(numeric_limits<int64_t>::max())) {
            error(loc, "Array size must be a positive value representable as 'int'");
            return false;
        }
        return is_valid_type(type->inner, loc);
    }
    if(type->kind == ast::TypeKind::Custom) {
        string resolved;
        if(resolve_in_ns(current_namespace, use_scopes, type->name, [&](const auto& k) { return symbols.lookup_struct(k); }, &resolved) ||
           resolve_in_ns(current_namespace, use_scopes, type->name, [&](const auto& k) { return symbols.lookup_enum(k); }, &resolved)) {
            const_cast<ast::TypeNode*>(type.get())->name = move(resolved);
        } else {
            error(loc, "Unknown type '" + type->name + "'");
            return false;
        }
    }
    return true;
}

bool TypeChecker::is_lvalue(const ast::Expr& expr) const {
    if(auto* var = dynamic_cast<const ast::VarExpr*>(&expr)) return symbols.lookup_var(var->name) != nullptr;
    const ast::Expr* base = nullptr;
    if(auto* member = dynamic_cast<const ast::MemberExpr*>(&expr)) base = member->object.get();
    if(auto* index = dynamic_cast<const ast::IndexExpr*>(&expr)) base = index->target.get();
    if(base) return (base->type && base->type->kind == ast::TypeKind::Ptr) || is_lvalue(*base);
    if(auto* un = dynamic_cast<const ast::UnaryExpr*>(&expr)) return un->op == TokenType::Star;
    return false;
}

bool TypeChecker::is_mutable_lvalue(const ast::Expr& expr) const {
    if(auto* var = dynamic_cast<const ast::VarExpr*>(&expr)) {
        const auto* symbol = symbols.lookup_var(var->name);
        return symbol && !symbol->is_const;
    }
    const ast::Expr* base = nullptr;
    if(auto* member = dynamic_cast<const ast::MemberExpr*>(&expr)) base = member->object.get();
    if(auto* index = dynamic_cast<const ast::IndexExpr*>(&expr)) base = index->target.get();
    if(base) return (base->type && base->type->kind == ast::TypeKind::Ptr) || is_mutable_lvalue(*base);
    if(auto* un = dynamic_cast<const ast::UnaryExpr*>(&expr)) return un->op == TokenType::Star;
    return false;
}

void TypeChecker::check_ref_argument(ast::Expr& arg, const ast::Type& type, bool is_const) {
    const auto actual = check_expr(arg);
    if(!actual) return;
    if(!ast::same_type(type, actual)) {
        error(arg.loc, "Reference requires exact type '" + type_name(type) + "', got '" +
            type_name(actual) + "'");
    } else if(is_const ? !is_lvalue(arg) : !is_mutable_lvalue(arg)) {
        error(arg.loc, is_const ? "Reference requires an lvalue" : "Mutable reference requires a mutable lvalue");
    }
}

ast::Type TypeChecker::check_array_literal(ast::ArrayLiteralExpr& expr, ast::Type expected_type) {
    if(expr.elements.empty()) {
        error(expr.loc, "Array literal cannot be empty");
        return nullptr;
    }

    ast::Type elem_hint = (expected_type && expected_type->kind == ast::TypeKind::Array)
        ? expected_type->inner
        : nullptr;

    ast::Type elem_type = elem_hint;
    for(const auto& element : expr.elements) {
        ast::Type next_type = check_expr(*element, elem_type);
        if(!elem_type) {
            elem_type = next_type;
        } else if(next_type && !is_assignable(elem_type, next_type)) {
            error(element->loc, "Array element type mismatch: expected '" +
                type_name(elem_type) + "', got '" + type_name(next_type) + "'");
        }
    }

    return elem_type ? ast::make_array(elem_type, expr.elements.size()) : nullptr;
}

ast::Type TypeChecker::check_index(ast::IndexExpr& expr) {
    ast::Type target_type = check_expr(*expr.target);
    ast::Type idx_type = check_expr(*expr.index);

    if(idx_type && !is_integer(idx_type)) {
        error(expr.index->loc, "Array index must be an integer, got '" + type_name(idx_type) + "'");
    }

    if(!target_type) return nullptr;
    if(target_type->kind == ast::TypeKind::Ptr) {
        if(target_type->inner && target_type->inner->kind == ast::TypeKind::Void) {
            error(expr.loc, "Cannot index a pointer to 'void'");
            return nullptr;
        }
        return target_type->inner;
    }
    if(target_type->kind != ast::TypeKind::Array) {
        error(expr.target->loc, "Cannot index into non-array type '" + type_name(target_type) + "'");
        return nullptr;
    }
    if(const auto* index = dynamic_cast<const ast::LiteralExpr*>(expr.index.get())) {
        if(auto* value = std::get_if<int64_t>(&index->value);
           value && (*value < 0 || static_cast<uint64_t>(*value) >= target_type->array_size)) {
            error(index->loc, "Array index is outside the declared bounds");
        }
    }
    return target_type->inner;
}

ast::Type TypeChecker::check_struct_init(ast::StructInitExpr& expr) {
    string resolved;
    const StructSymbol* sym = resolve_in_ns(current_namespace, use_scopes, expr.struct_name,
        [&](const auto& k) { return symbols.lookup_struct(k); }, &resolved);
    if(!sym) {
        error(expr.loc, "Unknown struct '" + expr.struct_name + "'");
        return nullptr;
    }
    expr.struct_name = move(resolved);

    std::unordered_set<string> seen;
    for(auto& field_init : expr.fields) {
        if(!seen.insert(field_init.name).second) {
            error(field_init.loc, "Duplicate field '" + field_init.name + "' in initializer");
            continue;
        }
        auto it = sym->fields.find(field_init.name);
        if(it == sym->fields.end()) {
            error(field_init.loc, "Struct '" + expr.struct_name + "' has no field named '" + field_init.name + "'");
            continue;
        }
        ast::Type val_type = check_expr(*field_init.value, it->second.type);
        if(val_type && !is_assignable(it->second.type, val_type)) {
            error(field_init.loc, "Field '" + field_init.name + "' expects '" +
                type_name(it->second.type) + "', got '" + type_name(val_type) + "'");
        }
    }

    if(seen.size() != sym->fields.size()) {
        for(const auto& fname : sym->field_order) {
            if(!seen.contains(fname)) {
                error(expr.loc, "Missing field '" + fname + "' in '" + expr.struct_name + "' initializer");
            }
        }
    }

    return ast::make_custom(expr.struct_name);
}

ast::Type TypeChecker::check_member(ast::MemberExpr& expr) {
    ast::Type obj_type = check_expr(*expr.object);
    if(!obj_type) return nullptr;

    if(obj_type->kind == ast::TypeKind::Ptr || obj_type->kind == ast::TypeKind::Ref) {
        expr.is_pointer_access = true;
        obj_type = obj_type->inner;
    }

    if(!obj_type || obj_type->kind != ast::TypeKind::Custom) {
        error(expr.loc, "Member access '.' requires a struct type, got '" + type_name(obj_type) + "'");
        return nullptr;
    }

    const StructSymbol* sym = symbols.lookup_struct(obj_type->name);
    if(!sym) {
        error(expr.loc, "Unknown struct '" + obj_type->name + "'");
        return nullptr;
    }

    auto it = sym->fields.find(expr.member);
    if(it == sym->fields.end()) {
        error(expr.loc, "Struct '" + obj_type->name + "' has no field named '" + expr.member + "'");
        return nullptr;
    }

    expr.field_index = it->second.index;
    return it->second.type;
}

// --- Expressions ---
ast::Type TypeChecker::check_expr(ast::Expr& expr, const ast::Type& expected) {
    ast::Type result = nullptr;

    if(auto* lit = dynamic_cast<ast::LiteralExpr*>(&expr))              result = check_literal(*lit, expected);
    else if(auto* var = dynamic_cast<ast::VarExpr*>(&expr))             result = check_var(*var);
    else if(auto* un = dynamic_cast<ast::UnaryExpr*>(&expr))            result = check_unary(*un, expected);
    else if(auto* bin = dynamic_cast<ast::BinaryExpr*>(&expr))          result = check_binary(*bin);
    else if(auto* cast = dynamic_cast<ast::CastExpr*>(&expr))           result = check_cast(*cast);
    else if(auto* sz = dynamic_cast<ast::SizeofExpr*>(&expr))           result = check_sizeof(*sz);

    else if(auto* call = dynamic_cast<ast::CallExpr*>(&expr))           result = check_call(*call);
    else if(auto* arr = dynamic_cast<ast::ArrayLiteralExpr*>(&expr))    result = check_array_literal(*arr, expected);
    else if(auto* idx = dynamic_cast<ast::IndexExpr*>(&expr))           result = check_index(*idx);
    else if(auto* st = dynamic_cast<ast::StructInitExpr*>(&expr))       result = check_struct_init(*st);
    else if(auto* mem = dynamic_cast<ast::MemberExpr*>(&expr))          result = check_member(*mem);

    expr.type = result;
    return result;
}
ast::Type TypeChecker::check_literal(ast::LiteralExpr& expr, const ast::Type& expected) {
    using enum ast::TypeKind;
    if(holds_alternative<std::nullptr_t>(expr.value)) return ast::make_ptr(ast::make_type(ast::TypeKind::Void));
    if(holds_alternative<bool>(expr.value))           return ast::make_type(Bool);
    if(holds_alternative<char>(expr.value))           return ast::make_type(Char);
    if(holds_alternative<string>(expr.value))         return ast::make_type(Str);

    if(auto* val = std::get_if<int64_t>(&expr.value)) {
        if(expected && is_float(expected)) {
            expr.value = static_cast<double>(*val);
            return expected;
        }
        if(expected && expected->kind == Int8) {
            if(*val < numeric_limits<int8_t>::min() || *val > numeric_limits<int8_t>::max()) {
                error(expr.loc, "Integer literal out of range for 'i8'");
            }
            return ast::make_type(Int8);
        }
        if(expected && expected->kind == Int16) {
            if(*val < numeric_limits<int16_t>::min() || *val > numeric_limits<int16_t>::max()) {
                error(expr.loc, "Integer literal out of range for 'i16'");
            }
            return ast::make_type(Int16);
        }
        if(expected && expected->kind == Int32) {
            if(*val < numeric_limits<int32_t>::min() || *val > numeric_limits<int32_t>::max()) {
                error(expr.loc, "Integer literal out of range for 'i32'");
            }
            return ast::make_type(Int32);
        }
        return ast::make_type(Int64);
    }

    if(auto* val = std::get_if<double>(&expr.value)) {
        if(expected && expected->kind == Float32) {
            if(*val < -static_cast<double>(numeric_limits<float>::max()) ||
                *val >  static_cast<double>(numeric_limits<float>::max())) {
                error(expr.loc, "Float literal out of range for 'f32'");
            }
            return ast::make_type(Float32);
        }
        return ast::make_type(Float64);
    }

    return nullptr;
}
ast::Type TypeChecker::check_var(ast::VarExpr& expr) {
    if(auto pos = expr.name.rfind("::"); pos != string::npos) {
        string enum_name = expr.name.substr(0, pos);
        string var_name = expr.name.substr(pos + 2);
        string resolved_enum;
        if(const EnumSymbol* es = resolve_in_ns(current_namespace, use_scopes, enum_name,
                [&](const auto& k) { return symbols.lookup_enum(k); }, &resolved_enum)) {
            if(es->variants.count(var_name)) {
                expr.name = resolved_enum + "::" + var_name;
                return ast::make_custom(resolved_enum);
            }
            error(expr.loc, "Enum '" + enum_name + "' has no variant '" + var_name + "'");
            return nullptr;
        }
    }
    string resolved_var;
    if(const VarSymbol* symbol = resolve_in_ns(current_namespace, use_scopes, expr.name,
            [&](const auto& k) { return symbols.lookup_var(k); }, &resolved_var)) {
        expr.name = move(resolved_var);
        if(symbol->type && symbol->type->kind == ast::TypeKind::Ref) {
            return symbol->type->inner;
        }
        return symbol->type;
    }
    string resolved_fn;
    if(const FuncSymbol* func = resolve_in_ns(current_namespace, use_scopes, expr.name,
            [&](const auto& k) { return symbols.lookup_func(k); }, &resolved_fn)) {
        expr.name = move(resolved_fn);
        return ast::make_func(func->param_types, func->return_type);
    }
    for(const auto& scope_list : use_scopes) {
        for(const auto& u : scope_list) {
            if(const EnumSymbol* es = symbols.lookup_enum(u.path)) {
                if(es->variants.count(expr.name)) {
                    expr.name = u.path + "::" + expr.name;
                    return ast::make_custom(u.path);
                }
            }
        }
    }

    error(expr.loc, "Undefined variable '" + expr.name + "'");
    return nullptr;
}
ast::Type TypeChecker::check_unary(ast::UnaryExpr& expr, const ast::Type& expected) {
    ast::Type operand_type = check_expr(*expr.operand, expr.op == TokenType::Minus ? expected : nullptr);
    if(!operand_type) return nullptr;

    switch (expr.op) {
        case TokenType::Minus:
            if(!is_numeric(operand_type)) {
                error(expr.loc, "Unary '-' requires a numeric type, got '" + type_name(operand_type) + "'");
                return nullptr;
            }
            return operand_type;

        case TokenType::Bang:
            if(!is_bool(operand_type)) {
                error(expr.loc, "Unary '!' requires 'bool', got '" + type_name(operand_type) + "'");
                return nullptr;
            }
            return ast::make_type(ast::TypeKind::Bool);

        case TokenType::Ampersand: {
            if(!is_mutable_lvalue(*expr.operand)) {
                error(expr.loc, "Cannot take a mutable pointer to a non-mutable lvalue");
                return nullptr;
            }
            return ast::make_ptr(operand_type);
        }

        case TokenType::Star:
            if(operand_type->kind != ast::TypeKind::Ptr && operand_type->kind != ast::TypeKind::Ref) {
                error(expr.loc, "Cannot dereference non-pointer type '" + type_name(operand_type) + "'");
                return nullptr;
            }
            if(operand_type->inner && operand_type->inner->kind == ast::TypeKind::Void) {
                error(expr.loc, "Cannot dereference a pointer to 'void'");
                return nullptr;
            }
            return operand_type->inner;

        case TokenType::PlusPlus:
        case TokenType::MinusMinus:
            if(!is_mutable_lvalue(*expr.operand)) {
                error(expr.loc, "Increment/decrement operand must be a mutable lvalue");
                return nullptr;
            }
            if(!is_numeric(operand_type)) {
                error(expr.loc, "Increment/decrement requires a numeric type, got '" + type_name(operand_type) + "'");
                return nullptr;
            }
            return operand_type;

        default:
            error(expr.loc, "Unknown unary operator");
            return nullptr;
    }
}
ast::Type TypeChecker::check_binary(ast::BinaryExpr& expr) {
    ast::Type left_type = check_expr(*expr.left);
    ast::Type right_type = check_expr(*expr.right, left_type);
    if(!left_type || !right_type) return nullptr;

    if(is_integer(left_type) && is_float(right_type)) {
        left_type = check_expr(*expr.left, right_type);
    }

    switch (expr.op) {
        case TokenType::AmpersandAmpersand:
        case TokenType::PipePipe:
            if(!is_bool(left_type) || !is_bool(right_type)) {
                error(expr.loc, "Logical operators '&&' and '||' require 'bool' operands");
                return nullptr;
            }
            return ast::make_type(ast::TypeKind::Bool);
        case TokenType::Plus: {
            bool is_str_concat =
                (left_type->kind == ast::TypeKind::Str || left_type->kind == ast::TypeKind::Char) &&
                (right_type->kind == ast::TypeKind::Str || right_type->kind == ast::TypeKind::Char) &&
                (left_type->kind == ast::TypeKind::Str || right_type->kind == ast::TypeKind::Str);

            if(is_str_concat) {
                return ast::make_type(ast::TypeKind::Str);
            }
            [[fallthrough]];
        }
        case TokenType::Minus:
        case TokenType::Star:
        case TokenType::Slash:
            if(!is_numeric(left_type) || !is_numeric(right_type)) {
                error(expr.loc, "Arithmetic operators require numeric operands");
                return nullptr;
            }
            if(!ast::same_type(left_type, right_type)) {
                error(expr.loc, "Mismatched operand types '" + type_name(left_type) +
                                "' and '" + type_name(right_type) + "'");
                return nullptr;
            }
            return left_type;

        case TokenType::Percent:
            if(!is_integer(left_type) || !is_integer(right_type) || !ast::same_type(left_type, right_type)) {
                error(expr.loc, "Operator '%' requires matching integer operands");
                return nullptr;
            }
            return left_type;

        case TokenType::Less:
        case TokenType::LessEqual:
        case TokenType::Greater:
        case TokenType::GreaterEqual: {
            bool valid = is_numeric(left_type) || left_type->kind == ast::TypeKind::Char;
            if(!valid || !ast::same_type(left_type, right_type)) {
                error(expr.loc, "Comparison requires matching numeric or char operands");
                return nullptr;
            }
            return ast::make_type(ast::TypeKind::Bool);
        }

        case TokenType::EqualEqual:
        case TokenType::BangEqual: {
            bool both_ptrs = (left_type->kind == ast::TypeKind::Ptr && right_type->kind == ast::TypeKind::Ptr);
            bool both_strs = (left_type->kind == ast::TypeKind::Str && right_type->kind == ast::TypeKind::Str);
            bool both_enums = (left_type->kind == ast::TypeKind::Custom &&
                               symbols.lookup_enum(left_type->name) != nullptr &&
                               ast::same_type(left_type, right_type));
            if(!both_ptrs && !both_strs && !both_enums && !is_numeric(left_type) && !is_bool(left_type) && left_type->kind != ast::TypeKind::Char) {
                error(expr.loc, "Cannot compare values of type '" + type_name(left_type) + "'");
                return nullptr;
            }
            if(!ast::same_type(left_type, right_type) && !is_assignable(left_type, right_type) && !is_assignable(right_type, left_type)) {
                error(expr.loc, "Mismatched types in comparison");
                return nullptr;
            }
            return ast::make_type(ast::TypeKind::Bool);
        }

        default:
            return nullptr;
    }
}
ast::Type TypeChecker::check_call(ast::CallExpr& expr) {
    if(expr.resolved_cast) return check_cast(*expr.resolved_cast);
    if(expr.pointer_cast_hint && expr.args.size() == 1) {
        const ast::Expr* base = expr.callee.get();
        while(auto* unary = dynamic_cast<const ast::UnaryExpr*>(base)) base = unary->operand.get();
        if(auto* name = dynamic_cast<const ast::VarExpr*>(base)) {
            auto visible = [&](const auto& lookup) {
                return resolve_in_ns(current_namespace, use_scopes, name->name, lookup);
            };
            const bool names_value =
                visible([&](const auto& key) { return symbols.lookup_var(key); }) ||
                visible([&](const auto& key) { return symbols.lookup_func(key); });
            auto target = expr.pointer_cast_hint;
            while(target && target->kind == ast::TypeKind::Ptr) target = target->inner;
            const bool names_type = target && (target->kind != ast::TypeKind::Custom ||
                resolve_in_ns(current_namespace, use_scopes, target->name,
                              [&](const auto& key) { return symbols.lookup_struct(key); }) ||
                resolve_in_ns(current_namespace, use_scopes, target->name,
                              [&](const auto& key) { return symbols.lookup_enum(key); }));
            if(!names_value && names_type) {
                expr.resolved_cast = std::make_unique<ast::CastExpr>(expr.pointer_cast_hint, move(expr.args.front()));
                expr.resolved_cast->loc = expr.loc;
                expr.args.clear();
                return check_cast(*expr.resolved_cast);
            }
        }
    }

    // Extension / Type method call
    if(auto* mem = dynamic_cast<ast::MemberExpr*>(expr.callee.get())) {
        ast::Type obj_t = check_expr(*mem->object);
        if(!obj_t) return nullptr;

        ast::Type base_t = (obj_t->kind == ast::TypeKind::Ref || obj_t->kind == ast::TypeKind::Ptr)
            ? obj_t->inner : obj_t;

        string method_name = ast::type_key(base_t) + "::" + mem->member;
        if(const FuncSymbol* func = symbols.lookup_func(method_name)) {
            bool expects_ref_self = !func->param_types.empty() &&
                                    func->param_types[0] &&
                                    func->param_types[0]->kind == ast::TypeKind::Ref;

            if(expects_ref_self && !func->is_const && obj_t->kind != ast::TypeKind::Ptr &&
               !is_mutable_lvalue(*mem->object)) {
                error(expr.loc, "Mutating method '" + mem->member + "' requires a mutable receiver");
                return func->return_type;
            }

            std::size_t min_user_args = (func->required_params > 0) ? (func->required_params - 1) : 0;
            std::size_t max_user_args = (func->param_types.size() > 0) ? (func->param_types.size() - 1) : 0;

            bool wrong_count = func->is_variadic
                ? (expr.args.size() < min_user_args)
                : (expr.args.size() < min_user_args || expr.args.size() > max_user_args);

            if(wrong_count) {
                error(expr.loc, "Method '" + mem->member + "' expects " +
                                (func->is_variadic ? "at least " : "") +
                                std::to_string(min_user_args) + " arguments, got " +
                                std::to_string(expr.args.size()));
                return func->return_type;
            }

            for(std::size_t i = 0; i < expr.args.size(); ++i) {
                if(i + 1 >= func->param_types.size()) {
                    check_expr(*expr.args[i]);
                    continue;
                }

                const ast::Type& expected_param = func->param_types[i + 1];
                if(expected_param && expected_param->kind == ast::TypeKind::Ref) {
                    check_ref_argument(*expr.args[i], expected_param->inner, func->param_const[i + 1]);
                    continue;
                }
                ast::Type arg_type = check_expr(*expr.args[i], expected_param);
                if(arg_type && !is_assignable(expected_param, arg_type)) {
                    error(expr.args[i]->loc, "Argument " + std::to_string(i + 1) + ": expected '" +
                        type_name(expected_param) + "', got '" + type_name(arg_type) + "'");
                }
            }

            // Rewrite `obj.method(args...)` to `Type::method(obj, args...)`
            auto target_var = std::make_unique<ast::VarExpr>(method_name);
            target_var->loc = mem->loc;
            target_var->type = ast::make_func(func->param_types, func->return_type);

            auto receiver = move(mem->object);
            if(expects_ref_self && obj_t->kind == ast::TypeKind::Ptr) {
                auto deref = std::make_unique<ast::UnaryExpr>(TokenType::Star, move(receiver));
                deref->loc = mem->loc;
                deref->type = base_t;
                receiver = move(deref);
            }
            expr.args.insert(expr.args.begin(), move(receiver));
            expr.callee = move(target_var);
            return func->return_type;
        }
    }

    // Direct call by function name 
    if(auto* callee_var = dynamic_cast<ast::VarExpr*>(expr.callee.get())) {
        string resolved;
        if(const FuncSymbol* func = resolve_in_ns(current_namespace, use_scopes, callee_var->name,
                [&](const auto& k) { return symbols.lookup_func(k); }, &resolved)) {
            callee_var->name = move(resolved);
            expr.callee->type = ast::make_func(func->param_types, func->return_type);

            bool wrong_count = func->is_variadic
                ? (expr.args.size() < func->required_params)
                : (expr.args.size() < func->required_params || expr.args.size() > func->param_types.size());

            if(wrong_count) {
                error(expr.loc, "Function '" + callee_var->name + "' expects " +
                                (func->is_variadic ? "at least " : "") +
                                std::to_string(func->required_params) + " arguments, got " +
                                std::to_string(expr.args.size()));
                return func->return_type;
            }

            for(std::size_t i = 0; i < expr.args.size(); ++i) {
                if(i >= func->param_types.size()) {
                    check_expr(*expr.args[i]); // Variadic trailing argument
                    continue;
                }

                const ast::Type& expected_param = func->param_types[i];
                if(expected_param && expected_param->kind == ast::TypeKind::Ref) {
                    check_ref_argument(*expr.args[i], expected_param->inner, func->param_const[i]);
                    continue;
                }
                ast::Type arg_type = check_expr(*expr.args[i], expected_param);
                if(arg_type && !is_assignable(expected_param, arg_type)) {
                    error(expr.args[i]->loc, "Argument " + std::to_string(i + 1) + ": expected '" +
                        type_name(expected_param) + "', got '" + type_name(arg_type) + "'");
                }
            }
            return func->return_type;
        }
    }

    ast::Type callee_type = check_expr(*expr.callee);
    if(!callee_type) return nullptr;
    if(callee_type->kind != ast::TypeKind::Func) {
        error(expr.callee->loc, "Expression of type '" + type_name(callee_type) + "' is not callable");
        return nullptr;
    }
    if(expr.args.size() != callee_type->param_types.size()) {
        error(expr.loc, "Expected " + std::to_string(callee_type->param_types.size()) +
                        " arguments, got " + std::to_string(expr.args.size()));
        return callee_type->inner;
    }
    for(std::size_t i = 0; i < expr.args.size(); ++i) {
        const ast::Type& expected_param = callee_type->param_types[i];
        if(expected_param && expected_param->kind == ast::TypeKind::Ref) {
            // First-class function types do not record a read-only qualifier.
            check_ref_argument(*expr.args[i], expected_param->inner, false);
            continue;
        }
        ast::Type arg_type = check_expr(*expr.args[i], expected_param);
        if(arg_type && !is_assignable(expected_param, arg_type)) {
            error(expr.args[i]->loc, "Argument " + std::to_string(i + 1) + ": expected '" +
                type_name(expected_param) + "', got '" + type_name(arg_type) + "'");
        }
    }
    return callee_type->inner;
}

ast::Type TypeChecker::check_cast(ast::CastExpr& expr) {
    if(!is_valid_type(expr.target_type, expr.loc)) return nullptr;
    ast::Type src = check_expr(*expr.expr);
    if(!src) return nullptr;

    if(ast::same_type(expr.target_type, src)) {
        return expr.target_type;
    }

    using enum ast::TypeKind;
    auto is_scalar = [this](const ast::Type& t) {
        return is_numeric(t) || t->kind == Bool || t->kind == Char;
    };

    // Scalar to Scalar
    if(is_scalar(expr.target_type) && is_scalar(src)) {
        return expr.target_type;
    }

    // Primitive to Str
    if(expr.target_type->kind == Str && is_scalar(src)) {
        return expr.target_type;
    }

    // Pointer / Str to Pointer / Str or Int to Pointer (`(*char)s`, `(str)buf`)
    auto is_ptr_like = [](const ast::Type& t) {
        return t->kind == Ptr || t->kind == Str;
    };
    if((is_ptr_like(expr.target_type) && (is_ptr_like(src) || is_integer(src))) ||
        (is_integer(expr.target_type) && is_ptr_like(src))) {
        return expr.target_type;
    }

    error(expr.loc, "Cannot cast '" + type_name(src) + "' to '" + type_name(expr.target_type) + "'");
    return nullptr;
}

ast::Type TypeChecker::check_sizeof(ast::SizeofExpr& expr) {
    if(!is_valid_type(expr.target_type, expr.loc)) {
        return nullptr;
    }
    if(expr.target_type->kind == ast::TypeKind::Void) {
        error(expr.loc, "Cannot apply 'sizeof' to incomplete type 'void'");
        return nullptr;
    }
    return ast::make_type(ast::TypeKind::Int64);
}


}