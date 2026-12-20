#include <algorithm>
#include <cctype>
#include <cassert>

#include "semantic/monomorphizer.hpp"

using std::string;
using std::vector;
using std::size_t;
using std::unique_ptr;
using std::make_unique;
using std::move;
using std::min;
using std::to_string;
using std::holds_alternative;
using std::find;
using std::remove_if;
using std::make_pair;

namespace lang {

namespace {

string namespace_of(const string& full_name) {
    auto pos = full_name.rfind("::");
    return (pos == string::npos) ? "" : full_name.substr(0, pos);
}

string sanitize_mangle_part(const ast::Type& t) {
    string raw = ast::type_key(t);
    string out;
    out.reserve(raw.size());
    for(char c : raw) {
        if(std::isalnum(static_cast<unsigned char>(c)) || c == '_') {
            out.push_back(c);
        } else if(c == '*') {
            out += "ptr_";
        } else if(c == '&') {
            out += "ref_";
        } else if(c == '<' || c == '>' || c == '[' || c == ']' || c == ':' || c == ';') {
            out.push_back('_');
        }
    }
    return out;
}

string mangle_generic_name(const string& base, const vector<ast::Type>& type_args) {
    if(type_args.empty()) return base;
    string res = base;
    for(const auto& arg : type_args) {
        res += "__" + sanitize_mangle_part(arg);
    }
    return res;
}

} // namespace

ast::Type Monomorphizer::subst_type(const ast::Type& t, const TypeSubst& tsub, const ConstSubst& csub) {
    if(!t) return nullptr;
    switch (t->kind) {
        case ast::TypeKind::Ptr:
            return ast::make_ptr(subst_type(t->inner, tsub, csub));
        case ast::TypeKind::Ref:
            return ast::make_ref(subst_type(t->inner, tsub, csub));
        case ast::TypeKind::Array: {
            size_t sz = t->array_size;
            string sp = t->array_size_param;
            if(!sp.empty()) {
                if(auto cit = csub.find(sp); cit != csub.end()) {
                    sz = static_cast<size_t>(cit->second);
                    sp.clear();
                }
            }
            return ast::make_array(subst_type(t->inner, tsub, csub), sz, move(sp));
        }
        case ast::TypeKind::Func: {
            vector<ast::Type> params;
            params.reserve(t->param_types.size());
            for(const auto& p : t->param_types) {
                params.push_back(subst_type(p, tsub, csub));
            }
            return ast::make_func(move(params), subst_type(t->inner, tsub, csub));
        }
        case ast::TypeKind::Custom: {
            if(t->type_args.empty()) {
                if(auto it = tsub.find(t->name); it != tsub.end()) {
                    return it->second;
                }
                return t;
            }
            vector<ast::Type> new_args;
            new_args.reserve(t->type_args.size());
            for(const auto& a : t->type_args) {
                new_args.push_back(subst_type(a, tsub, csub));
            }
            return ast::make_custom(t->name, move(new_args));
        }
        default:
            return t;
    }
}

unique_ptr<ast::Expr> Monomorphizer::clone_expr(const ast::Expr& expr, const TypeSubst& tsub, const ConstSubst& csub) {
    if(auto* lit = dynamic_cast<const ast::LiteralExpr*>(&expr)) {
        auto n = make_unique<ast::LiteralExpr>(lit->value);
        n->loc = lit->loc;
        return n;
    }
    if(auto* var = dynamic_cast<const ast::VarExpr*>(&expr)) {
        if(auto cit = csub.find(var->name); cit != csub.end()) {
            auto n = make_unique<ast::LiteralExpr>(cit->second);
            n->loc = var->loc;
            return n;
        }
        auto n = make_unique<ast::VarExpr>(var->name);
        n->loc = var->loc;
        return n;
    }
    if(auto* un = dynamic_cast<const ast::UnaryExpr*>(&expr)) {
        auto n = make_unique<ast::UnaryExpr>(un->op, clone_expr(*un->operand, tsub, csub), un->is_postfix);
        n->loc = un->loc;
        return n;
    }
    if(auto* bin = dynamic_cast<const ast::BinaryExpr*>(&expr)) {
        auto n = make_unique<ast::BinaryExpr>(
            bin->op,
            clone_expr(*bin->left, tsub, csub),
            clone_expr(*bin->right, tsub, csub)
        );
        n->loc = bin->loc;
        return n;
    }
    if(auto* call = dynamic_cast<const ast::CallExpr*>(&expr)) {
        if(call->resolved_cast) return clone_expr(*call->resolved_cast, tsub, csub);
        vector<unique_ptr<ast::Expr>> args;
        args.reserve(call->args.size());
        for(const auto& a : call->args) {
            args.push_back(clone_expr(*a, tsub, csub));
        }
        vector<ast::Type> targs;
        targs.reserve(call->type_args.size());
        for(const auto& ta : call->type_args) {
            targs.push_back(subst_type(ta, tsub, csub));
        }
        auto n = make_unique<ast::CallExpr>(clone_expr(*call->callee, tsub, csub), move(args), move(targs));
        n->pointer_cast_hint = subst_type(call->pointer_cast_hint, tsub, csub);
        n->loc = call->loc;
        return n;
    }
    if(auto* cast = dynamic_cast<const ast::CastExpr*>(&expr)) {
        auto n = make_unique<ast::CastExpr>(subst_type(cast->target_type, tsub, csub), clone_expr(*cast->expr, tsub, csub));
        n->loc = cast->loc;
        return n;
    }
    if(auto* sz = dynamic_cast<const ast::SizeofExpr*>(&expr)) {
        auto n = make_unique<ast::SizeofExpr>(subst_type(sz->target_type, tsub, csub));
        n->loc = sz->loc;
        return n;
    }
    if(auto* arr = dynamic_cast<const ast::ArrayLiteralExpr*>(&expr)) {
        vector<unique_ptr<ast::Expr>> elems;
        elems.reserve(arr->elements.size());
        for(const auto& e : arr->elements) {
            elems.push_back(clone_expr(*e, tsub, csub));
        }
        auto n = make_unique<ast::ArrayLiteralExpr>(move(elems));
        n->loc = arr->loc;
        return n;
    }
    if(auto* idx = dynamic_cast<const ast::IndexExpr*>(&expr)) {
        auto n = make_unique<ast::IndexExpr>(clone_expr(*idx->target, tsub, csub), clone_expr(*idx->index, tsub, csub));
        n->loc = idx->loc;
        return n;
    }
    if(auto* st = dynamic_cast<const ast::StructInitExpr*>(&expr)) {
        vector<ast::FieldInit> fields;
        fields.reserve(st->fields.size());
        for(const auto& f : st->fields) {
            fields.push_back(ast::FieldInit{f.name, clone_expr(*f.value, tsub, csub), f.loc});
        }
        vector<ast::Type> targs;
        targs.reserve(st->type_args.size());
        for(const auto& ta : st->type_args) {
            targs.push_back(subst_type(ta, tsub, csub));
        }
        auto n = make_unique<ast::StructInitExpr>(st->struct_name, move(fields), move(targs));
        n->loc = st->loc;
        return n;
    }
    if(auto* mem = dynamic_cast<const ast::MemberExpr*>(&expr)) {
        auto n = make_unique<ast::MemberExpr>(clone_expr(*mem->object, tsub, csub), mem->member);
        n->loc = mem->loc;
        return n;
    }
    return nullptr;
}

ast::BlockStmt Monomorphizer::clone_block(const ast::BlockStmt& blk, const TypeSubst& tsub, const ConstSubst& csub) {
    vector<unique_ptr<ast::Stmt>> stmts;
    stmts.reserve(blk.stmts.size());
    for(const auto& s : blk.stmts) {
        if(auto c = clone_stmt(*s, tsub, csub)) {
            stmts.push_back(move(c));
        }
    }
    ast::BlockStmt out(move(stmts));
    out.loc = blk.loc;
    return out;
}

unique_ptr<ast::Stmt> Monomorphizer::clone_stmt(const ast::Stmt& stmt, const TypeSubst& tsub, const ConstSubst& csub) {
    if(auto* vd = dynamic_cast<const ast::VarDecl*>(&stmt)) {
        auto init = vd->init ? clone_expr(*vd->init, tsub, csub) : nullptr;
        auto n = make_unique<ast::VarDecl>(vd->name, subst_type(vd->type, tsub, csub), move(init), vd->is_const);
        n->loc = vd->loc;
        return n;
    }
    if(auto* blk = dynamic_cast<const ast::BlockStmt*>(&stmt)) {
        return make_unique<ast::BlockStmt>(clone_block(*blk, tsub, csub));
    }
    if(auto* asg = dynamic_cast<const ast::AssignStmt*>(&stmt)) {
        auto n = make_unique<ast::AssignStmt>(clone_expr(*asg->target, tsub, csub), clone_expr(*asg->value, tsub, csub), asg->op);
        n->loc = asg->loc;
        return n;
    }
    if(auto* ret = dynamic_cast<const ast::ReturnStmt*>(&stmt)) {
        auto val = ret->value ? clone_expr(*ret->value, tsub, csub) : nullptr;
        auto n = make_unique<ast::ReturnStmt>(move(val));
        n->loc = ret->loc;
        return n;
    }
    if(auto* ifs = dynamic_cast<const ast::IfStmt*>(&stmt)) {
        auto else_b = ifs->else_branch ? clone_stmt(*ifs->else_branch, tsub, csub) : nullptr;
        auto n = make_unique<ast::IfStmt>(
            clone_expr(*ifs->cond, tsub, csub),
            clone_block(ifs->then_branch, tsub, csub),
            move(else_b)
        );
        n->loc = ifs->loc;
        return n;
    }
    if(auto* wh = dynamic_cast<const ast::WhileStmt*>(&stmt)) {
        auto n = make_unique<ast::WhileStmt>(clone_expr(*wh->cond, tsub, csub), clone_block(wh->body, tsub, csub));
        n->loc = wh->loc;
        return n;
    }
    if(auto* lp = dynamic_cast<const ast::LoopStmt*>(&stmt)) {
        auto n = make_unique<ast::LoopStmt>(clone_block(lp->body, tsub, csub));
        n->loc = lp->loc;
        return n;
    }
    if(auto* fr = dynamic_cast<const ast::ForStmt*>(&stmt)) {
        auto start = fr->start ? clone_expr(*fr->start, tsub, csub) : nullptr;
        auto end = fr->end ? clone_expr(*fr->end, tsub, csub) : nullptr;
        auto step = fr->step ? clone_expr(*fr->step, tsub, csub) : nullptr;
        auto n = make_unique<ast::ForStmt>(fr->var_name, move(start), move(end), move(step), clone_block(fr->body, tsub, csub));
        n->loc = fr->loc;
        return n;
    }
    if(auto* sw = dynamic_cast<const ast::SwitchStmt*>(&stmt)) {
        vector<ast::SwitchCase> cases;
        cases.reserve(sw->cases.size());
        for(const auto& c : sw->cases) {
            vector<unique_ptr<ast::Expr>> pats;
            pats.reserve(c.patterns.size());
            for(const auto& p : c.patterns) {
                pats.push_back(clone_expr(*p, tsub, csub));
            }
            cases.emplace_back(move(pats), clone_block(c.body, tsub, csub), c.is_default, c.loc);
        }
        auto n = make_unique<ast::SwitchStmt>(clone_expr(*sw->target, tsub, csub), move(cases));
        n->loc = sw->loc;
        return n;
    }
    if(auto* br = dynamic_cast<const ast::BreakStmt*>(&stmt)) {
        auto n = make_unique<ast::BreakStmt>();
        n->loc = br->loc;
        return n;
    }
    if(auto* cn = dynamic_cast<const ast::ContinueStmt*>(&stmt)) {
        auto n = make_unique<ast::ContinueStmt>();
        n->loc = cn->loc;
        return n;
    }
    if(auto* es = dynamic_cast<const ast::ExprStmt*>(&stmt)) {
        auto n = make_unique<ast::ExprStmt>(clone_expr(*es->expr, tsub, csub));
        n->loc = es->loc;
        return n;
    }
    return nullptr;
}

string Monomorphizer::instantiate_struct(const string& base_name, const vector<ast::Type>& type_args, SourceLocation loc) {
    string mangled = mangle_generic_name(base_name, type_args);
    if(instantiated_structs.contains(mangled)) {
        return mangled;
    }
    auto it = struct_templates.find(base_name);
    if(it == struct_templates.end()) {
        diagnostics.report(Stage::Semantic, loc, "Unknown generic struct '" + base_name + "'");
        return mangled;
    }
    const ast::StructDecl* tmpl = it->second;
    if(tmpl->type_params.size() != type_args.size()) {
        diagnostics.report(Stage::Semantic, loc,
            "Struct '" + base_name + "' expects " + to_string(tmpl->type_params.size()) +
            " type arguments, got " + to_string(type_args.size()));
        return mangled;
    }
    instantiated_structs.insert(mangled);
    struct_instantiations[mangled] = {base_name, type_args};

    TypeSubst tsub;
    for(size_t i = 0; i < tmpl->type_params.size(); ++i) {
        tsub[tmpl->type_params[i]] = type_args[i];
    }
    ConstSubst csub;
    vector<ast::StructField> fields;
    fields.reserve(tmpl->fields.size());
    for(const auto& f : tmpl->fields) {
        ast::Type ft = subst_type(f.type, tsub, csub);
        rewrite_type(ft, f.loc);
        struct_fields[mangled][f.name] = ft;
        fields.push_back(ast::StructField{f.name, ft, f.loc});
    }
    ast::StructDecl concrete(mangled, move(fields));
    concrete.loc = tmpl->loc;
    generated_structs.push_back(move(concrete));
    return mangled;
}

string Monomorphizer::instantiate_func(const string& base_name, const vector<ast::Type>& type_args, SourceLocation loc) {
    string mangled = mangle_generic_name(base_name, type_args);
    if(instantiated_funcs.contains(mangled)) {
        return mangled;
    }
    auto it = func_templates.find(base_name);
    if(it == func_templates.end()) {
        diagnostics.report(Stage::Semantic, loc, "Unknown generic function '" + base_name + "'");
        return mangled;
    }
    const ast::FuncDecl* tmpl = it->second;
    if(tmpl->type_params.size() != type_args.size()) {
        diagnostics.report(Stage::Semantic, loc,
            "Function '" + base_name + "' expects " + to_string(tmpl->type_params.size()) +
            " type arguments, got " + to_string(type_args.size()));
        return mangled;
    }
    instantiated_funcs.insert(mangled);
    TypeSubst tsub;
    for(size_t i = 0; i < tmpl->type_params.size(); ++i) {
        tsub[tmpl->type_params[i]] = type_args[i];
    }
    ConstSubst csub;
    vector<ast::Param> params;
    params.reserve(tmpl->params.size());
    for(const auto& p : tmpl->params) {
        ast::Type pt = subst_type(p.type, tsub, csub);
        rewrite_type(pt, p.loc);
        auto def_init = p.init ? clone_expr(*p.init, tsub, csub) : nullptr;
        if(def_init) rewrite_expr(*def_init);
        ast::Param cp(p.name, pt, move(def_init), p.is_const);
        cp.loc = p.loc;
        params.push_back(move(cp));
    }
    ast::Type ret = subst_type(tmpl->return_type, tsub, csub);
    rewrite_type(ret, tmpl->loc);
    func_return_types[mangled] = ret;

    auto saved_vars = var_types;
    for(const auto& p : params) {
        if(p.type) var_types[p.name] = p.type;
    }
    ast::BlockStmt body = clone_block(tmpl->body, tsub, csub);
    rewrite_block(body);
    var_types = move(saved_vars);

    ast::FuncDecl cfn(mangled, move(params), ret, move(body));
    cfn.loc = tmpl->loc;
    cfn.is_const = tmpl->is_const;
    generated_funcs.push_back(move(cfn));
    return mangled;
}

void Monomorphizer::ensure_method_on_type(const ast::Type& receiver_t, const string& method_name) {
    if(!receiver_t) return;

    auto instantiate_matched = [&](const ast::FuncDecl* fn, const string& concrete_name,
                                   const TypeSubst& tsub, const ConstSubst& csub) {
        instantiated_funcs.insert(concrete_name);

        string saved_ns = current_namespace;
        current_namespace = namespace_of(fn->name);

        vector<ast::Param> params;
        params.reserve(fn->params.size());
        for(const auto& p : fn->params) {
            ast::Type pt = subst_type(p.type, tsub, csub);
            rewrite_type(pt, p.loc);
            auto def_init = p.init ? clone_expr(*p.init, tsub, csub) : nullptr;
            if(def_init) rewrite_expr(*def_init);
            ast::Param cp(p.name, pt, move(def_init), p.is_const);
            cp.loc = p.loc;
            params.push_back(move(cp));
        }

        ast::Type ret = subst_type(fn->return_type, tsub, csub);
        rewrite_type(ret, fn->loc);
        func_return_types[concrete_name] = ret;

        auto saved_vars = var_types;
        for(const auto& p : params) {
            if(p.type) var_types[p.name] = p.type;
        }
        ast::BlockStmt body = clone_block(fn->body, tsub, csub);
        rewrite_block(body);
        var_types = move(saved_vars);

        current_namespace = move(saved_ns);

        ast::FuncDecl cfn(concrete_name, move(params), ret, move(body));
        cfn.loc = fn->loc;
        cfn.is_const = fn->is_const;
        generated_funcs.push_back(move(cfn));
    };

    // Fixed array `[T; N]`
    if(receiver_t->kind == ast::TypeKind::Array) {
        string arr_key = ast::type_key(receiver_t);
        string concrete_name = arr_key + "::" + method_name;
        if(instantiated_funcs.contains(concrete_name)) return;

        for(const ast::FuncDecl* fn : extend_templates) {
            if(fn->params.empty()) continue;
            auto sep = fn->name.rfind("::");
            if(sep == string::npos || fn->name.substr(sep + 2) != method_name) continue;

            ast::Type self_t = fn->params[0].type;
            if(!self_t || self_t->kind != ast::TypeKind::Ref || !self_t->inner ||
                self_t->inner->kind != ast::TypeKind::Array) {
                continue;
            }
            ast::Type pat_arr = self_t->inner;

            TypeSubst tsub;
            ConstSubst csub;
            if(pat_arr->inner && pat_arr->inner->kind == ast::TypeKind::Custom && pat_arr->inner->type_args.empty()) {
                if(find(fn->type_params.begin(), fn->type_params.end(), pat_arr->inner->name) != fn->type_params.end()) {
                    tsub[pat_arr->inner->name] = receiver_t->inner;
                } else if(!ast::same_type(pat_arr->inner, receiver_t->inner)) {
                    continue;
                }
            } else if(!ast::same_type(pat_arr->inner, receiver_t->inner)) {
                continue;
            }

            if(!pat_arr->array_size_param.empty()) {
                csub[pat_arr->array_size_param] = static_cast<int64_t>(receiver_t->array_size);
            } else if(pat_arr->array_size != receiver_t->array_size) {
                continue;
            }

            instantiate_matched(fn, concrete_name, tsub, csub);
            return;
        }
        return;
    }

    // Monomorphized generic struct
    if(receiver_t->kind == ast::TypeKind::Custom) {
        auto sit = struct_instantiations.find(receiver_t->name);
        if(sit == struct_instantiations.end()) return;
        const string& base_name = sit->second.first;
        const vector<ast::Type>& type_args = sit->second.second;

        string concrete_name = receiver_t->name + "::" + method_name;
        if(instantiated_funcs.contains(concrete_name)) return;

        string template_method = base_name + "::" + method_name;
        for(const ast::FuncDecl* fn : extend_templates) {
            if(fn->name != template_method || fn->type_params.size() != type_args.size()) continue;
            TypeSubst tsub;
            ConstSubst csub;
            for(size_t i = 0; i < fn->type_params.size(); ++i) {
                tsub[fn->type_params[i]] = type_args[i];
            }
            instantiate_matched(fn, concrete_name, tsub, csub);
            return;
        }
    }
}

void Monomorphizer::infer_type_args(const ast::Type& param_t, const ast::Type& arg_t, TypeSubst& inferred) {
    if(!param_t || !arg_t) return;
    if(param_t->kind == ast::TypeKind::Custom && param_t->type_args.empty()) {
        inferred.try_emplace(param_t->name, arg_t);
        return;
    }
    if((param_t->kind == ast::TypeKind::Ptr || param_t->kind == ast::TypeKind::Ref || param_t->kind == ast::TypeKind::Array) &&
        param_t->kind == arg_t->kind) {
        infer_type_args(param_t->inner, arg_t->inner, inferred);
        return;
    }
    if(param_t->kind == ast::TypeKind::Custom && arg_t->kind == ast::TypeKind::Custom &&
        param_t->name == arg_t->name && param_t->type_args.size() == arg_t->type_args.size()) {
        for(size_t i = 0; i < param_t->type_args.size(); ++i) {
            infer_type_args(param_t->type_args[i], arg_t->type_args[i], inferred);
        }
    }
}

ast::Type Monomorphizer::guess_expr_type(const ast::Expr& expr) {
    if(auto* lit = dynamic_cast<const ast::LiteralExpr*>(&expr)) {
        if(holds_alternative<int64_t>(lit->value))     return ast::make_type(ast::TypeKind::Int64);
        if(holds_alternative<double>(lit->value))      return ast::make_type(ast::TypeKind::Float64);
        if(holds_alternative<bool>(lit->value))        return ast::make_type(ast::TypeKind::Bool);
        if(holds_alternative<char>(lit->value))        return ast::make_type(ast::TypeKind::Char);
        if(holds_alternative<string>(lit->value))      return ast::make_type(ast::TypeKind::Str);
    }
    if(auto* var = dynamic_cast<const ast::VarExpr*>(&expr)) {
        if(auto it = var_types.find(var->name); it != var_types.end()) {
            auto type = it->second;
            return type && type->kind == ast::TypeKind::Ref ? type->inner : type;
        }
        if(auto sep = var->name.rfind("::"); sep != string::npos &&
           known_enums.contains(var->name.substr(0, sep))) return ast::make_custom(var->name.substr(0, sep));
    }
    if(auto* cast = dynamic_cast<const ast::CastExpr*>(&expr)) return cast->target_type;
    if(dynamic_cast<const ast::SizeofExpr*>(&expr)) return ast::make_type(ast::TypeKind::Int64);
    if(auto* un = dynamic_cast<const ast::UnaryExpr*>(&expr)) {
        ast::Type inner = guess_expr_type(*un->operand);
        if(!inner) return nullptr;
        if(un->op == TokenType::Ampersand) return ast::make_ptr(inner);
        if(un->op == TokenType::Bang) return ast::make_type(ast::TypeKind::Bool);
        if(un->op == TokenType::Star && (inner->kind == ast::TypeKind::Ptr || inner->kind == ast::TypeKind::Ref)) {
            return inner->inner;
        }
        return inner;
    }
    if(auto* bin = dynamic_cast<const ast::BinaryExpr*>(&expr)) {
        switch(bin->op) {
            case TokenType::EqualEqual: case TokenType::BangEqual:
            case TokenType::Less: case TokenType::LessEqual:
            case TokenType::Greater: case TokenType::GreaterEqual:
            case TokenType::AmpersandAmpersand: case TokenType::PipePipe:
                return ast::make_type(ast::TypeKind::Bool);
            default: break;
        }
        ast::Type lt = guess_expr_type(*bin->left);
        ast::Type rt = guess_expr_type(*bin->right);
        if(bin->op == TokenType::Plus) {
            if(lt && lt->kind == ast::TypeKind::Str) return lt;
            if(rt && rt->kind == ast::TypeKind::Str) return rt;
        }
        if(rt && (rt->kind == ast::TypeKind::Float32 || rt->kind == ast::TypeKind::Float64) &&
           dynamic_cast<const ast::LiteralExpr*>(bin->left.get())) return rt;
        return lt ? lt : rt;
    }
    if(auto* call = dynamic_cast<const ast::CallExpr*>(&expr)) {
        if(auto* var = dynamic_cast<const ast::VarExpr*>(call->callee.get())) {
            if(auto t = guess_expr_type(*var); t && t->kind == ast::TypeKind::Func) return t->inner;
            if(auto it = func_return_types.find(current_namespace + "::" + var->name);
               it != func_return_types.end()) return it->second;
            if(auto it = func_return_types.find(var->name); it != func_return_types.end()) return it->second;
            for(auto it = active_uses.rbegin(); it != active_uses.rend(); ++it) {
                if(auto found = func_return_types.find(it->path + "::" + var->name);
                   found != func_return_types.end()) return found->second;
                if(it->path.ends_with("::" + var->name)) {
                    if(auto found = func_return_types.find(it->path); found != func_return_types.end()) return found->second;
                }
            }
        } else if(auto* mem = dynamic_cast<const ast::MemberExpr*>(call->callee.get())) {
            auto receiver = guess_expr_type(*mem->object);
            if(receiver && receiver->kind == ast::TypeKind::Ptr) receiver = receiver->inner;
            if(receiver) {
                const auto name = ast::type_key(receiver) + "::" + mem->member;
                if(auto it = func_return_types.find(name); it != func_return_types.end()) return it->second;
            }
        }
        if(auto t = guess_expr_type(*call->callee); t && t->kind == ast::TypeKind::Func) return t->inner;
        if(call->pointer_cast_hint) return call->pointer_cast_hint;
    }
    if(auto* st = dynamic_cast<const ast::StructInitExpr*>(&expr)) {
        return ast::make_custom(st->struct_name);
    }
    if(auto* arr = dynamic_cast<const ast::ArrayLiteralExpr*>(&expr)) {
        if(!arr->elements.empty()) {
            ast::Type elem = guess_expr_type(*arr->elements[0]);
            if(elem) return ast::make_array(elem, arr->elements.size());
        }
    }
    if(auto* mem = dynamic_cast<const ast::MemberExpr*>(&expr)) {
        ast::Type obj_t = guess_expr_type(*mem->object);
        while(obj_t && (obj_t->kind == ast::TypeKind::Ptr || obj_t->kind == ast::TypeKind::Ref)) {
            obj_t = obj_t->inner;
        }
        if(obj_t && obj_t->kind == ast::TypeKind::Custom) {
            if(auto sit = struct_fields.find(obj_t->name); sit != struct_fields.end()) {
                if(auto fit = sit->second.find(mem->member); fit != sit->second.end()) {
                    return fit->second;
                }
            }
        }
    }
    if(auto* idx = dynamic_cast<const ast::IndexExpr*>(&expr)) {
        ast::Type obj_t = guess_expr_type(*idx->target);
        if(obj_t && (obj_t->kind == ast::TypeKind::Array || obj_t->kind == ast::TypeKind::Ptr || obj_t->kind == ast::TypeKind::Ref)) {
            return obj_t->inner;
        }
    }
    return nullptr;
}

void Monomorphizer::rewrite_type(ast::Type& t, SourceLocation loc) {
    if(!t) return;
    if(t->kind == ast::TypeKind::Ptr) {
        ast::Type inner = t->inner;
        rewrite_type(inner, loc);
        t = ast::make_ptr(inner);
    } else if(t->kind == ast::TypeKind::Ref) {
        ast::Type inner = t->inner;
        rewrite_type(inner, loc);
        t = ast::make_ref(inner);
    } else if(t->kind == ast::TypeKind::Array) {
        ast::Type inner = t->inner;
        rewrite_type(inner, loc);
        t = ast::make_array(inner, t->array_size, t->array_size_param);
    } else if(t->kind == ast::TypeKind::Func) {
        vector<ast::Type> params = t->param_types;
        for(auto& p : params) rewrite_type(p, loc);
        ast::Type ret = t->inner;
        rewrite_type(ret, loc);
        t = ast::make_func(move(params), ret);
        } else if(t->kind == ast::TypeKind::Custom) {
        auto resolve_template = [&](const std::string& raw) -> std::string {
            if(struct_templates.contains(raw)) return raw;
            if(!current_namespace.empty()) {
                std::string ns = current_namespace;
                while(true) {
                    std::string cand = ns + "::" + raw;
                    if(struct_templates.contains(cand)) return cand;
                    auto sep = ns.rfind("::");
                    if(sep == std::string::npos) break;
                    ns = ns.substr(0, sep);
                }
            }
            for(auto uit = active_uses.rbegin(); uit != active_uses.rend(); ++uit) {
                if(uit->path.ends_with("::" + raw) && struct_templates.contains(uit->path)) return uit->path;
                std::string cand = uit->path + "::" + raw;
                if(struct_templates.contains(cand)) return cand;
            }
            return raw;
        };

        auto resolve_concrete = [&](const std::string& raw) -> std::string {
            if(struct_fields.contains(raw) || known_enums.contains(raw)) return raw;
            if(!current_namespace.empty()) {
                std::string ns = current_namespace;
                while(true) {
                    std::string cand = ns + "::" + raw;
                    if(struct_fields.contains(cand) || known_enums.contains(cand)) return cand;
                    auto sep = ns.rfind("::");
                    if(sep == std::string::npos) break;
                    ns = ns.substr(0, sep);
                }
            }
            for(auto uit = active_uses.rbegin(); uit != active_uses.rend(); ++uit) {
                if(uit->path.ends_with("::" + raw) && (struct_fields.contains(uit->path) || known_enums.contains(uit->path))) {
                    return uit->path;
                }
                std::string cand = uit->path + "::" + raw;
                if(struct_fields.contains(cand) || known_enums.contains(cand)) return cand;
            }
            return raw;
        };

        if(!t->type_args.empty()) {
            vector<ast::Type> args = t->type_args;
            for(auto& a : args) rewrite_type(a, loc);
            string target_name = resolve_template(t->name);
            string mangled = instantiate_struct(target_name, args, loc);
            t = ast::make_custom(move(mangled));
        } else {
            string resolved = resolve_concrete(t->name);
            if(resolved != t->name) {
                t = ast::make_custom(move(resolved));
            }
        }
    }
}

void Monomorphizer::rewrite_expr(ast::Expr& expr) {
    if(auto* un = dynamic_cast<ast::UnaryExpr*>(&expr)) {
        rewrite_expr(*un->operand);
    } else if(auto* bin = dynamic_cast<ast::BinaryExpr*>(&expr)) {
        rewrite_expr(*bin->left);
        rewrite_expr(*bin->right);
    } else if(auto* cast = dynamic_cast<ast::CastExpr*>(&expr)) {
        rewrite_expr(*cast->expr);
        rewrite_type(cast->target_type, cast->loc);
    } else if(auto* sz = dynamic_cast<ast::SizeofExpr*>(&expr)) {
        rewrite_type(sz->target_type, sz->loc);
    } else if(auto* arr = dynamic_cast<ast::ArrayLiteralExpr*>(&expr)) {
        for(auto& e : arr->elements) rewrite_expr(*e);
    } else if(auto* idx = dynamic_cast<ast::IndexExpr*>(&expr)) {
        rewrite_expr(*idx->target);
        rewrite_expr(*idx->index);
    } else if(auto* mem = dynamic_cast<ast::MemberExpr*>(&expr)) {
        rewrite_expr(*mem->object);
    } else if(auto* st = dynamic_cast<ast::StructInitExpr*>(&expr)) {
        for(auto& f : st->fields) rewrite_expr(*f.value);
        if(!st->type_args.empty()) {
            for(auto& a : st->type_args) rewrite_type(a, st->loc);
            st->struct_name = instantiate_struct(st->struct_name, st->type_args, st->loc);
            st->type_args.clear();
        }
    } else if(auto* call = dynamic_cast<ast::CallExpr*>(&expr)) {
        rewrite_type(call->pointer_cast_hint, call->loc);
        rewrite_expr(*call->callee);
        for(auto& a : call->args) rewrite_expr(*a);
        if(auto* mem = dynamic_cast<ast::MemberExpr*>(call->callee.get())) {
            ast::Type recv_t = guess_expr_type(*mem->object);
            while(recv_t && (recv_t->kind == ast::TypeKind::Ptr || recv_t->kind == ast::TypeKind::Ref)) {
                recv_t = recv_t->inner;
            }
            if(recv_t) {
                ensure_method_on_type(recv_t, mem->member);
            }
        } else if(auto* cv = dynamic_cast<ast::VarExpr*>(call->callee.get())) {
            auto fit = func_templates.find(cv->name);
            if(fit == func_templates.end() && !current_namespace.empty()) {
                fit = func_templates.find(current_namespace + "::" + cv->name);
            }
            if(fit == func_templates.end()) {
                for(const auto& u : active_uses) {
                    fit = func_templates.find(u.path + "::" + cv->name);
                    if(fit != func_templates.end()) break;
                }
            }
            if(fit != func_templates.end()) {
                const ast::FuncDecl* tmpl = fit->second;
                vector<ast::Type> resolved_args = call->type_args;
                for(auto& a : resolved_args) rewrite_type(a, call->loc);
                if(resolved_args.empty()) {
                    TypeSubst inferred;
                    size_t count = min(tmpl->params.size(), call->args.size());
                    for(size_t i = 0; i < count; ++i) {
                        ast::Type arg_t = guess_expr_type(*call->args[i]);
                        if(arg_t) {
                            infer_type_args(tmpl->params[i].type, arg_t, inferred);
                        }
                    }
                    for(const auto& tp : tmpl->type_params) {
                        if(auto iit = inferred.find(tp); iit != inferred.end()) {
                            resolved_args.push_back(iit->second);
                        }
                    }
                }
                if(resolved_args.size() == tmpl->type_params.size()) {
                    cv->name = instantiate_func(fit->first, resolved_args, call->loc);
                    call->type_args.clear();
                } else {
                    diagnostics.report(Stage::Semantic, call->loc,
                        "Could not infer type arguments for generic function '" + cv->name + "'");
                }
            }
        }
    }
}

void Monomorphizer::rewrite_block(ast::BlockStmt& blk) {
    auto saved_vars = var_types;
    const auto saved_uses = active_uses.size();
    for(auto& s : blk.stmts) {
        if(s) rewrite_stmt(*s);
    }
    var_types = move(saved_vars);
    active_uses.erase(active_uses.begin() + static_cast<std::ptrdiff_t>(saved_uses), active_uses.end());
}

void Monomorphizer::rewrite_stmt(ast::Stmt& stmt) {
    if(auto* vd = dynamic_cast<ast::VarDecl*>(&stmt)) {
        rewrite_type(vd->type, vd->loc);
        if(vd->init) rewrite_expr(*vd->init);
        if(vd->type) var_types[vd->name] = vd->type;
        else if(vd->init) var_types[vd->name] = guess_expr_type(*vd->init);
    } else if(auto* ud = dynamic_cast<ast::UseDecl*>(&stmt)) {
        active_uses.push_back(*ud);
    } else if(auto* blk = dynamic_cast<ast::BlockStmt*>(&stmt)) {
        rewrite_block(*blk);
    } else if(auto* asg = dynamic_cast<ast::AssignStmt*>(&stmt)) {
        rewrite_expr(*asg->target);
        rewrite_expr(*asg->value);
    } else if(auto* ret = dynamic_cast<ast::ReturnStmt*>(&stmt)) {
        if(ret->value) rewrite_expr(*ret->value);
    } else if(auto* ifs = dynamic_cast<ast::IfStmt*>(&stmt)) {
        rewrite_expr(*ifs->cond);
        rewrite_block(ifs->then_branch);
        if(ifs->else_branch) rewrite_stmt(*ifs->else_branch);
    } else if(auto* wh = dynamic_cast<ast::WhileStmt*>(&stmt)) {
        rewrite_expr(*wh->cond);
        rewrite_block(wh->body);
    } else if(auto* lp = dynamic_cast<ast::LoopStmt*>(&stmt)) {
        rewrite_block(lp->body);
    } else if(auto* fr = dynamic_cast<ast::ForStmt*>(&stmt)) {
        if(fr->start) rewrite_expr(*fr->start);
        if(fr->end) rewrite_expr(*fr->end);
        if(fr->step) rewrite_expr(*fr->step);
        auto saved_vars = var_types;
        var_types[fr->var_name] = ast::make_type(ast::TypeKind::Int64);
        rewrite_block(fr->body);
        var_types = move(saved_vars);
    } else if(auto* sw = dynamic_cast<ast::SwitchStmt*>(&stmt)) {
        rewrite_expr(*sw->target);
        for(auto& c : sw->cases) {
            for(auto& p : c.patterns) rewrite_expr(*p);
            rewrite_block(c.body);
        }
    } else if(auto* es = dynamic_cast<ast::ExprStmt*>(&stmt)) {
        if(es->expr) rewrite_expr(*es->expr);
    }
}

void Monomorphizer::run(ast::Program& program, const vector<const ast::Program*>& imports) {
    generated_structs.clear();
    generated_funcs.clear();
    var_types.clear();

    active_uses = program.uses;

    auto collect_from = [&](const ast::Program& prog, bool is_import) {
        for(const auto& ed : prog.enums) {
            known_enums.insert(ed.name);
        }
        for(const auto& s : prog.structs) {
            if(!s.type_params.empty()) {
                struct_templates[s.name] = &s;
            } else {
                if(is_import) {
                    instantiated_structs.insert(s.name);
                }
                for(const auto& f : s.fields) {
                    struct_fields[s.name][f.name] = f.type;
                }
            }
        }
        for(const auto& fn : prog.functions) {
            if(!fn.type_params.empty()) {
                func_templates[fn.name] = &fn;
                if(fn.name.find("::") != string::npos) {
                    extend_templates.push_back(&fn);
                }
            } else {
                func_return_types[fn.name] = fn.return_type;
                if(is_import) {
                    instantiated_funcs.insert(fn.name);
                }
            }
        }
    };
    for(const auto* imp : imports) collect_from(*imp, true);
    collect_from(program, false);

    for(auto& s : program.structs) {
        if(!s.type_params.empty()) continue;
        current_namespace = namespace_of(s.name);
        for(auto& f : s.fields) {
            rewrite_type(f.type, f.loc);
            struct_fields[s.name][f.name] = f.type;
        }
    }
    current_namespace.clear();

    for(auto& g : program.globals) {
        current_namespace = namespace_of(g.name);
        rewrite_type(g.type, g.loc);
        if(g.init) rewrite_expr(*g.init);
        if(g.type) var_types[g.name] = g.type;
        else if(g.init) var_types[g.name] = guess_expr_type(*g.init);
    }
    current_namespace.clear();

    const auto module_vars = var_types;
    for(auto& fn : program.functions) {
        if(!fn.type_params.empty()) continue;
        var_types = module_vars;
        current_namespace = namespace_of(fn.name);
        for(auto& p : fn.params) {
            rewrite_type(p.type, p.loc);
            if(p.init) rewrite_expr(*p.init);
            if(p.type) var_types[p.name] = p.type;
        }
        rewrite_type(fn.return_type, fn.loc);
        rewrite_block(fn.body);
    }
    current_namespace.clear();

    for(auto& gs : generated_structs) {
        program.structs.push_back(move(gs));
    }
    for(auto& gf : generated_funcs) {
        program.functions.push_back(move(gf));
    }
}

}