#include "codegen.hpp"
#include "diagnostics.hpp"

#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Verifier.h>
#include <unordered_set>
#include "mangler.hpp"

using std::unordered_map;
using std::vector;

using std::string;
using std::unique_ptr;

using std::make_unique;
using std::move;
using std::get_if;

namespace lang {
    
// --- Scope & Type Helpers ---
void Codegen::enter_scope() {
    locals.emplace_back();
}

void Codegen::exit_scope() {
    if(!locals.empty()) {
        locals.pop_back();
    }
}

Codegen::VarSlot* Codegen::lookup_local(const string& name) {
    for(auto it = locals.rbegin(); it != locals.rend(); ++it) {
        auto found = it->find(name);
        if(found != it->end()) return &found->second;
    }
    return nullptr;
}

llvm::Type* Codegen::to_llvm_type(const ast::Type& type) {
    if(!type) return builder.getVoidTy();

    using enum ast::TypeKind;
    switch (type->kind) {
        case Void:      return builder.getVoidTy();
        case Int8:      return builder.getInt8Ty();
        case Int16:     return builder.getInt16Ty();
        case Int32:     return builder.getInt32Ty();
        case Int64:     return builder.getInt64Ty();
        case Float32:   return builder.getFloatTy();
        case Float64:   return builder.getDoubleTy();
        case Bool:      return builder.getInt1Ty();
        case Char:      return builder.getInt8Ty();
        case Str:
        case Ptr:
        case Ref:       return llvm::PointerType::getUnqual(context);
        
        case Array:
            return llvm::ArrayType::get(to_llvm_type(type->inner), type->array_size);
        case Custom: {
            if(enum_values.count(type->name)) {
                return builder.getInt64Ty();
            }
            auto it = struct_types.find(type->name);
            return it != struct_types.end() ? it->second : builder.getVoidTy();
        }
        case Func: return llvm::PointerType::getUnqual(context);

        default:        return builder.getVoidTy();
    }
}

llvm::AllocaInst* Codegen::create_entry_alloca(llvm::Function* func, const string& name, llvm::Type* type) {
    llvm::IRBuilder<> tmp_builder(&func->getEntryBlock(), func->getEntryBlock().begin());
    return tmp_builder.CreateAlloca(type, nullptr, name);
}

llvm::Value* Codegen::coerce_value(llvm::Value* value, llvm::Type* type, SourceLocation loc) {
    if(!value) return nullptr;
    auto* from = value->getType();
    if(from == type) return value;
    if(from->isIntegerTy() && type->isIntegerTy() &&
       from->getIntegerBitWidth() < type->getIntegerBitWidth()) {
        return builder.CreateSExt(value, type, "sext");
    }
    if(from->isFloatTy() && type->isDoubleTy()) return builder.CreateFPExt(value, type, "fpext");
    diagnostics.report(Stage::Codegen, loc, "Cannot lower this implicit type conversion");
    return nullptr;
}

llvm::Value* Codegen::checked_array_element(llvm::Value* array, llvm::Value* index, const ast::Type& type) {
    if(!array || !index) return nullptr;
    index = builder.CreateSExtOrTrunc(index, builder.getInt64Ty(), "array.index");
    auto* fn = builder.GetInsertBlock()->getParent();
    auto* in_bounds = llvm::BasicBlock::Create(context, "array.in.bounds", fn);
    auto* out_of_bounds = llvm::BasicBlock::Create(context, "array.out.of.bounds", fn);
    // Array lengths are bounded to the nonnegative signed range, so unsigned comparison
    // also excludes every negative index. The access exists only in the checked block.
    builder.CreateCondBr(builder.CreateICmpULT(index, builder.getInt64(type->array_size)),
                         in_bounds, out_of_bounds);
    builder.SetInsertPoint(out_of_bounds);
    builder.CreateIntrinsic(llvm::Intrinsic::trap, llvm::ArrayRef<llvm::Type*>{}, llvm::ArrayRef<llvm::Value*>{});
    builder.CreateUnreachable();
    builder.SetInsertPoint(in_bounds);
    return builder.CreateGEP(to_llvm_type(type), array, {builder.getInt64(0), index}, "elemptr");
}

llvm::Value* Codegen::get_lvalue_ptr(const ast::Expr& expr) {
    if(auto* var = dynamic_cast<const ast::VarExpr*>(&expr)) {
        if(auto* slot = lookup_local(var->name)) {
            if(slot->is_ref) {
                return builder.CreateLoad(slot->type, slot->alloca, var->name + "_ptr");
            }
            return slot->alloca;
        }
        if(auto it = globals.find(var->name); it != globals.end()) return it->second;
    }
    if(auto* un = dynamic_cast<const ast::UnaryExpr*>(&expr)) {
        if(un->op == TokenType::Star) return gen_expr(*un->operand);
    }
    if(auto* idx = dynamic_cast<const ast::IndexExpr*>(&expr)) {
        llvm::Value* idx_val = gen_expr(*idx->index);
        if(!idx_val || !idx->target->type) return nullptr;
        if(idx->target->type->kind == ast::TypeKind::Ptr) {
            llvm::Value* base_ptr = gen_expr(*idx->target);
            return base_ptr ? builder.CreateGEP(to_llvm_type(idx->type), base_ptr, idx_val, "ptridx") : nullptr;
        }
        llvm::Value* arr_ptr = get_lvalue_ptr(*idx->target);
        if(!arr_ptr && idx->target->type->kind == ast::TypeKind::Array) {
            if(auto* value = gen_expr(*idx->target)) {
                arr_ptr = create_entry_alloca(builder.GetInsertBlock()->getParent(), "array.tmp", value->getType());
                builder.CreateStore(value, arr_ptr);
            }
        }
        return checked_array_element(arr_ptr, idx_val, idx->target->type);
    }
    if(auto* mem = dynamic_cast<const ast::MemberExpr*>(&expr)) {
        bool is_var_ref = false;
        if(auto* obj_var = dynamic_cast<const ast::VarExpr*>(mem->object.get())) {
            if(auto* slot = lookup_local(obj_var->name); slot && slot->is_ref) {
                is_var_ref = true;
            }
        }

        llvm::Value* base_ptr = nullptr;
        ast::Type struct_ast_type = mem->object->type;
        if(mem->object->type && mem->object->type->kind == ast::TypeKind::Ptr) {
            base_ptr = gen_expr(*mem->object);
            struct_ast_type = mem->object->type->inner;
        } else if(is_var_ref) {
            base_ptr = get_lvalue_ptr(*mem->object);
        } else {
            base_ptr = get_lvalue_ptr(*mem->object);
        }

        if(!base_ptr) return nullptr;
        llvm::Type* struct_ty = to_llvm_type(struct_ast_type);
        return builder.CreateStructGEP(struct_ty, base_ptr, mem->field_index, mem->member + "_ptr");
    }
    return nullptr;
}
llvm::Type* Codegen::get_win64_sret_type(const ast::FuncDecl& func) {
#ifdef _WIN32
    if(!func.is_extern || !func.return_type || func.return_type->kind != ast::TypeKind::Custom) {
        return nullptr;
    }
    llvm::Type* ret_ty = to_llvm_type(func.return_type);
    if(ret_ty && ret_ty->isStructTy() &&
        module->getDataLayout().getTypeAllocSize(ret_ty) > 8) {
        return ret_ty;
    }
#else
    (void)func;
#endif
    return nullptr;
}

// --- Declarations & Statements ---
void Codegen::declare_func(const ast::FuncDecl& func) {
    vector<llvm::Type*> param_types;
    FuncMeta meta;
    meta.mangled_name = Mangler::mangle_func(func, scope_path);
    meta.sret_type = get_win64_sret_type(func);
    meta.const_receiver = func.is_const;

    std::size_t extra = meta.sret_type ? 1 : 0;
    meta.ref_params.reserve(func.params.size());
    meta.default_inits.reserve(func.params.size());
    param_types.reserve(func.params.size() + extra);

    if(meta.sret_type) {
        param_types.push_back(llvm::PointerType::getUnqual(context));
    }

    for(const auto& param : func.params) {
        param_types.push_back(to_llvm_type(param.type));
        meta.ref_params.push_back(param.type && param.type->kind == ast::TypeKind::Ref);
        meta.default_inits.push_back(param.init.get());
    }

    if(func.name == "main" && !func.params.empty()) {
        param_types = {
            llvm::Type::getInt32Ty(context),
            llvm::PointerType::getUnqual(context)
        };
    }

    auto* ret_type = meta.sret_type ? builder.getVoidTy() : to_llvm_type(func.return_type);
    auto* func_type = llvm::FunctionType::get(ret_type, param_types, func.is_variadic);
    llvm::Function* fn = module->getFunction(meta.mangled_name);
    if(!fn) {
        fn = llvm::Function::Create(func_type, llvm::Function::ExternalLinkage, meta.mangled_name, module.get());
    } else if(!func.is_extern || fn->getFunctionType() != func_type) {
        diagnostics.report(Stage::Codegen, func.loc, "Conflicting LLVM declaration for '" + func.name + "'");
        return;
    }

    if(meta.sret_type) {
        llvm::AttrBuilder ab(context);
        ab.addStructRetAttr(meta.sret_type);
        fn->addParamAttrs(0, ab);
    }

    funcs[func.name] = move(meta);
}
void Codegen::gen_func(const ast::FuncDecl& func) {
    if(func.is_extern) return;

    auto it = funcs.find(func.name);
    if(it == funcs.end()) return;
    llvm::Function* llvm_func = module->getFunction(it->second.mangled_name);
    if(!llvm_func) return;

    auto saved_insert = builder.saveIP();
    auto saved_loops = move(loop_stack);
    auto saved_locals = move(locals);
    loop_stack.clear();
    locals.clear();
    std::size_t prev_scope_size = scope_path.size();
    std::size_t start = 0;
    while(true) {
        std::size_t pos = func.name.find("::", start);
        if(pos == std::string::npos) {
            scope_path.push_back(func.name.substr(start));
            break;
        }
        scope_path.push_back(func.name.substr(start, pos - start));
        start = pos + 2;
    }

    auto* entry = llvm::BasicBlock::Create(context, "entry", llvm_func);
    builder.SetInsertPoint(entry);
    enter_scope();

    llvm::Value* prev_sret = current_sret_ptr;
    current_sret_ptr = it->second.sret_type ? llvm_func->getArg(0) : nullptr;
    if(current_sret_ptr) {
        current_sret_ptr->setName("sret");
    }

    std::size_t arg_offset = it->second.sret_type ? 1 : 0;
    if(func.name == "main" && !func.params.empty()) {
        if(func.params.size() == 1) {
            const auto& param = func.params[0];
            llvm::Argument* argv_arg = llvm_func->getArg(1);
            argv_arg->setName(param.name);
            llvm::Type* param_t = to_llvm_type(param.type);
            llvm::AllocaInst* alloca = create_entry_alloca(llvm_func, param.name, param_t);
            builder.CreateStore(argv_arg, alloca);
            locals.back()[param.name] = VarSlot{alloca, param_t, false, nullptr};
        } else if(func.params.size() == 2) {
            const auto& argc_param = func.params[0];
            llvm::Argument* argc_arg = llvm_func->getArg(0);
            argc_arg->setName(argc_param.name);
            llvm::Type* argc_t = to_llvm_type(argc_param.type);
            llvm::AllocaInst* argc_alloca = create_entry_alloca(llvm_func, argc_param.name, argc_t);
            llvm::Value* cast_argc = builder.CreateIntCast(argc_arg, argc_t, true);
            builder.CreateStore(cast_argc, argc_alloca);
            locals.back()[argc_param.name] = VarSlot{argc_alloca, argc_t, false, nullptr};

            const auto& argv_param = func.params[1];
            llvm::Argument* argv_arg = llvm_func->getArg(1);
            argv_arg->setName(argv_param.name);
            llvm::Type* argv_t = to_llvm_type(argv_param.type);
            llvm::AllocaInst* argv_alloca = create_entry_alloca(llvm_func, argv_param.name, argv_t);
            builder.CreateStore(argv_arg, argv_alloca);
            locals.back()[argv_param.name] = VarSlot{argv_alloca, argv_t, false, nullptr};
        }
    } else {
        for(std::size_t i = 0; i < func.params.size(); ++i) {
            llvm::Argument* arg = llvm_func->getArg(i + arg_offset);
            const auto& param = func.params[i];
            arg->setName(param.name);
            llvm::Type* param_t = to_llvm_type(param.type);
            llvm::AllocaInst* alloca = create_entry_alloca(llvm_func, param.name, param_t);
            builder.CreateStore(arg, alloca);

            bool is_ref = param.type && param.type->kind == ast::TypeKind::Ref;
            llvm::Type* pointee_t = is_ref ? to_llvm_type(param.type->inner) : nullptr;
            locals.back()[param.name] = VarSlot{alloca, param_t, is_ref, pointee_t};
        }
    }

    gen_block(func.body, false);

    if(!builder.GetInsertBlock()->getTerminator()) {
        if(llvm_func->getReturnType()->isVoidTy()) {
            builder.CreateRetVoid();
        } else {
            builder.CreateRet(llvm::Constant::getNullValue(llvm_func->getReturnType()));
        }
    }

    current_sret_ptr = prev_sret;
    exit_scope();
    scope_path.resize(prev_scope_size);
    loop_stack = move(saved_loops);
    locals = move(saved_locals);
    std::string verification_error;
    llvm::raw_string_ostream output(verification_error);
    if(llvm::verifyFunction(*llvm_func, &output)) {
        diagnostics.report(Stage::Codegen, func.loc, "Invalid LLVM IR for '" + func.name + "': " + output.str());
    }
    builder.restoreIP(saved_insert);
}

void Codegen::gen_global(const ast::VarDecl& decl) {
    llvm::Type* llvm_t = to_llvm_type(decl.type);
    llvm::Constant* init_val = llvm::Constant::getNullValue(llvm_t);

    if(decl.init) {
        if(auto* si = dynamic_cast<const ast::StructInitExpr*>(decl.init.get())) {
            if(auto* st_ty = llvm::dyn_cast<llvm::StructType>(llvm_t)) {
                std::vector<llvm::Constant*> fields(st_ty->getNumElements(), nullptr);
                for(unsigned i = 0; i < st_ty->getNumElements(); ++i) {
                    fields[i] = llvm::Constant::getNullValue(st_ty->getElementType(i));
                }
                auto idx_map_it = struct_field_indices.find(si->struct_name);
                if(idx_map_it != struct_field_indices.end()) {
                    for(const auto& f : si->fields) {
                        auto fit = idx_map_it->second.find(f.name);
                        if(fit != idx_map_it->second.end() && f.value) {
                            if(auto* val = gen_expr(*f.value)) {
                                if(auto* c = llvm::dyn_cast<llvm::Constant>(val)) {
                                    fields[fit->second] = c;
                                }
                            }
                        }
                    }
                }
                init_val = llvm::ConstantStruct::get(st_ty, fields);
            }
        } else if(auto* val = gen_expr(*decl.init)) {
            if(auto* c = llvm::dyn_cast<llvm::Constant>(val)) {
                init_val = c;
            }
        }
    }

    std::string mangled = Mangler::mangle_global(decl.name, scope_path);
    auto* gv = new llvm::GlobalVariable(
        *module, llvm_t, decl.is_const, llvm::GlobalValue::ExternalLinkage, init_val, mangled
    );
    globals[decl.name] = gv;
}

void Codegen::gen_var_decl(const ast::VarDecl& decl) {
    llvm::Function* func = builder.GetInsertBlock()->getParent();

    if(decl.type && decl.type->kind == ast::TypeKind::Ref) {
        llvm::Type* ptr_t = llvm::PointerType::getUnqual(context);
        llvm::Type* pointee_t = to_llvm_type(decl.type->inner);
        llvm::AllocaInst* alloca = create_entry_alloca(func, decl.name, ptr_t);
        llvm::Value* target_ptr = get_lvalue_ptr(*decl.init);
        if(!target_ptr) {
            diagnostics.report(Stage::Codegen, decl.loc, "Could not lower reference initializer");
            return;
        }
        builder.CreateStore(target_ptr, alloca);
        locals.back()[decl.name] = VarSlot{alloca, ptr_t, true, pointee_t};
        return;
    }

    llvm::Type* llvm_t = to_llvm_type(decl.type);
    llvm::AllocaInst* alloca = create_entry_alloca(func, decl.name, llvm_t);

    llvm::Value* init_val = decl.init ? gen_expr(*decl.init) : llvm::Constant::getNullValue(llvm_t);
    if(auto* converted = coerce_value(init_val, llvm_t, decl.loc)) builder.CreateStore(converted, alloca);

    locals.back()[decl.name] = VarSlot{alloca, llvm_t};
}

void Codegen::gen_block(const ast::BlockStmt& block, bool create_scope) {
    if(create_scope) enter_scope();
    for(const auto& stmt : block.stmts) {
        auto* bb = builder.GetInsertBlock();
        if(!bb || bb->getTerminator()) break;
        if(stmt) gen_stmt(*stmt);
    }
    if(create_scope) exit_scope();
}

void Codegen::gen_stmt(const ast::Stmt& stmt) {
    if(dynamic_cast<const ast::UseDecl*>(&stmt))     return;
    if(auto* v  = dynamic_cast<const ast::VarDecl*>(&stmt))     return gen_var_decl(*v);
    if(auto* fn = dynamic_cast<const ast::FuncDecl*>(&stmt))    { declare_func(*fn); return gen_func(*fn); }
    if(auto* b  = dynamic_cast<const ast::BlockStmt*>(&stmt))   return gen_block(*b, true);
    if(auto* a  = dynamic_cast<const ast::AssignStmt*>(&stmt))  return gen_assign(*a);
    if(auto* r  = dynamic_cast<const ast::ReturnStmt*>(&stmt))  return gen_return(*r);
    if(auto* i  = dynamic_cast<const ast::IfStmt*>(&stmt))      return gen_if(*i);
    if(auto* w  = dynamic_cast<const ast::WhileStmt*>(&stmt))   return gen_while(*w);
    if(auto* f  = dynamic_cast<const ast::ForStmt*>(&stmt))     return gen_for(*f);
    if(auto* l  = dynamic_cast<const ast::LoopStmt*>(&stmt))    return gen_loop(*l);
    if(auto* sw = dynamic_cast<const ast::SwitchStmt*>(&stmt))  return gen_switch(*sw);

    if(auto* e  = dynamic_cast<const ast::ExprStmt*>(&stmt))    { if(e->expr) gen_expr(*e->expr); return; }
    if(dynamic_cast<const ast::BreakStmt*>(&stmt))    { if(!loop_stack.empty()) builder.CreateBr(loop_stack.back().second); return; }
    if(dynamic_cast<const ast::ContinueStmt*>(&stmt)) { if(!loop_stack.empty()) builder.CreateBr(loop_stack.back().first); return; }

    diagnostics.report(Stage::Codegen, stmt.loc,
        "internal: unhandled statement kind in codegen", Severity::Error);
}

void Codegen::gen_assign(const ast::AssignStmt& stmt) {
    llvm::Value* ptr = get_lvalue_ptr(*stmt.target);
    llvm::Value* val = gen_expr(*stmt.value);
    if(!ptr || !val) {
        diagnostics.report(Stage::Codegen, stmt.loc, "Could not lower assignment");
        return;
    }

    llvm::Type* target_ty = to_llvm_type(stmt.target->type);
    val = coerce_value(val, target_ty, stmt.loc);
    if(!val) return;

    if(stmt.op != TokenType::Equal) {
        llvm::Value* cur = builder.CreateLoad(target_ty, ptr, "curval");
        bool is_float = target_ty->isFloatingPointTy();
        switch (stmt.op) {
            case TokenType::PlusEqual:    val = is_float ? builder.CreateFAdd(cur, val, "fadd") : builder.CreateAdd(cur, val, "add"); break;
            case TokenType::MinusEqual:   val = is_float ? builder.CreateFSub(cur, val, "fsub") : builder.CreateSub(cur, val, "sub"); break;
            case TokenType::StarEqual:    val = is_float ? builder.CreateFMul(cur, val, "fmul") : builder.CreateMul(cur, val, "mul"); break;
            case TokenType::SlashEqual:   val = is_float ? builder.CreateFDiv(cur, val, "fdiv") : builder.CreateSDiv(cur, val, "sdiv"); break;
            case TokenType::PercentEqual: val = builder.CreateSRem(cur, val, "srem"); break;
            default: break;
        }
    }

    builder.CreateStore(val, ptr);
}

void Codegen::gen_return(const ast::ReturnStmt& stmt) {
    llvm::Function* F = builder.GetInsertBlock()->getParent();
    llvm::Type* ret_t = F->getReturnType();

    if(!stmt.value) {
        if(ret_t->isVoidTy()) builder.CreateRetVoid();
        else builder.CreateRet(llvm::Constant::getNullValue(ret_t));
        return;
    }

    llvm::Value* v = gen_expr(*stmt.value);
    if(!v) {
        diagnostics.report(Stage::Codegen, stmt.loc,
            "internal: return expression produced no LLVM value", Severity::Error);
        if(ret_t->isVoidTy()) builder.CreateRetVoid();
        else builder.CreateRet(llvm::Constant::getNullValue(ret_t));
        return;
    }

    if(current_sret_ptr) {
        builder.CreateStore(v, current_sret_ptr);
        builder.CreateRetVoid();
        return;
    }

    if(auto* converted = coerce_value(v, ret_t, stmt.loc)) builder.CreateRet(converted);
    else builder.CreateUnreachable();
}

void Codegen::gen_if(const ast::IfStmt& stmt) {
    llvm::Function* func = builder.GetInsertBlock()->getParent();
    llvm::Value* cond = gen_expr_or_fallback(*stmt.cond, builder.getInt1Ty());

    auto* then_bb = llvm::BasicBlock::Create(context, "then", func);
    auto* else_bb = stmt.else_branch ? llvm::BasicBlock::Create(context, "else", func) : nullptr;
    auto* merge_bb = llvm::BasicBlock::Create(context, "ifcont", func);

    builder.CreateCondBr(cond, then_bb, else_bb ? else_bb : merge_bb);

    // Then branch
    builder.SetInsertPoint(then_bb);
    gen_block(stmt.then_branch, true);
    if(!builder.GetInsertBlock()->getTerminator()) {
        builder.CreateBr(merge_bb);
    }

    // Else branch
    if(else_bb) {
        builder.SetInsertPoint(else_bb);
        gen_stmt(*stmt.else_branch);
        if(!builder.GetInsertBlock()->getTerminator()) {
            builder.CreateBr(merge_bb);
        }
    }

    builder.SetInsertPoint(merge_bb);
}

void Codegen::gen_while(const ast::WhileStmt& stmt) {
    llvm::Function* func = builder.GetInsertBlock()->getParent();

    auto* cond_bb = llvm::BasicBlock::Create(context, "whilecond", func);
    auto* body_bb = llvm::BasicBlock::Create(context, "whilebody", func);
    auto* end_bb  = llvm::BasicBlock::Create(context, "whileend", func);

    builder.CreateBr(cond_bb);

    builder.SetInsertPoint(cond_bb);
    llvm::Value* cond = gen_expr_or_fallback(*stmt.cond, builder.getInt1Ty());
    builder.CreateCondBr(cond, body_bb, end_bb);

    builder.SetInsertPoint(body_bb);
    loop_stack.push_back({cond_bb, end_bb});
    gen_block(stmt.body, true);
    loop_stack.pop_back();
    if(!builder.GetInsertBlock()->getTerminator()) {
        builder.CreateBr(cond_bb);
    }

    builder.SetInsertPoint(end_bb);
}

void Codegen::gen_for(const ast::ForStmt& stmt) {
    llvm::Function* func = builder.GetInsertBlock()->getParent();
    llvm::Type* i64_t = builder.getInt64Ty();

    enter_scope();
    llvm::AllocaInst* var_alloca = create_entry_alloca(func, stmt.var_name, i64_t);
    auto range_value = [&](const ast::Expr& expr) {
        return coerce_value(gen_expr_or_fallback(expr, i64_t), i64_t, expr.loc);
    };
    llvm::Value* start_val = range_value(*stmt.start);
    llvm::Value* end_val = range_value(*stmt.end);
    llvm::Value* step_val = stmt.step ? range_value(*stmt.step) : builder.getInt64(1);
    if(!start_val || !end_val || !step_val) {
        exit_scope();
        return;
    }
    builder.CreateStore(start_val, var_alloca);
    locals.back()[stmt.var_name] = VarSlot{var_alloca, i64_t};
    auto* positive = builder.CreateICmpSGT(step_val, builder.getInt64(0), "forstep.positive");
    auto* negative = builder.CreateICmpSLT(step_val, builder.getInt64(0), "forstep.negative");

    auto* cond_bb = llvm::BasicBlock::Create(context, "forcond", func);
    auto* body_bb = llvm::BasicBlock::Create(context, "forbody", func);
    auto* step_bb = llvm::BasicBlock::Create(context, "forstep", func);
    auto* end_bb  = llvm::BasicBlock::Create(context, "forend", func);

    builder.CreateBr(cond_bb);

    builder.SetInsertPoint(cond_bb);
    llvm::Value* cur_val = builder.CreateLoad(i64_t, var_alloca, stmt.var_name);
    auto* ascending = builder.CreateAnd(positive, builder.CreateICmpSLT(cur_val, end_val));
    auto* descending = builder.CreateAnd(negative, builder.CreateICmpSGT(cur_val, end_val));
    builder.CreateCondBr(builder.CreateOr(ascending, descending, "forcmp"), body_bb, end_bb);

    builder.SetInsertPoint(body_bb);
    loop_stack.push_back({step_bb, end_bb});
    gen_block(stmt.body, true);
    loop_stack.pop_back();
    if(!builder.GetInsertBlock()->getTerminator()) {
        builder.CreateBr(step_bb);
    }

    builder.SetInsertPoint(step_bb);
    auto* next = builder.CreateIntrinsic(llvm::Intrinsic::sadd_with_overflow, {i64_t},
                                        {builder.CreateLoad(i64_t, var_alloca), step_val});
    builder.CreateStore(builder.CreateExtractValue(next, {0}), var_alloca);
    builder.CreateCondBr(builder.CreateExtractValue(next, {1}), end_bb, cond_bb);

    exit_scope();
    builder.SetInsertPoint(end_bb);
}

void Codegen::gen_loop(const ast::LoopStmt& stmt) {
    llvm::Function* func = builder.GetInsertBlock()->getParent();

    auto* body_bb = llvm::BasicBlock::Create(context, "loopbody", func);
    auto* end_bb  = llvm::BasicBlock::Create(context, "loopend", func);

    builder.CreateBr(body_bb);

    builder.SetInsertPoint(body_bb);
    loop_stack.push_back({body_bb, end_bb});
    gen_block(stmt.body, true);
    loop_stack.pop_back();
    if(!builder.GetInsertBlock()->getTerminator()) {
        builder.CreateBr(body_bb);
    }

    builder.SetInsertPoint(end_bb);
}

void Codegen::gen_switch(const ast::SwitchStmt& stmt) {
    llvm::Value* cond = gen_expr(*stmt.target);
    if(!cond) return;

    llvm::Function* fn = builder.GetInsertBlock()->getParent();
    llvm::BasicBlock* merge_bb = llvm::BasicBlock::Create(context, "sw.end", fn);
    llvm::BasicBlock* default_bb = merge_bb;

    vector<llvm::BasicBlock*> case_bbs;
    case_bbs.reserve(stmt.cases.size());
    for(std::size_t i = 0; i < stmt.cases.size(); ++i) {
        auto* bb = llvm::BasicBlock::Create(context, stmt.cases[i].is_default ? "sw.default" : "sw.case", fn);
        case_bbs.push_back(bb);
        if(stmt.cases[i].is_default) default_bb = bb;
    }

    // Collect constant patterns while still in the pre-switch basic block
    vector<vector<llvm::ConstantInt*>> case_consts(stmt.cases.size());
    unsigned total_cases = 0;
    std::unordered_set<int64_t> seen;
    for(std::size_t i = 0; i < stmt.cases.size(); ++i) {
        if(stmt.cases[i].is_default) continue;
        for(const auto& pat : stmt.cases[i].patterns) {
            llvm::Value* pv = gen_expr(*pat);
            auto* ci = llvm::dyn_cast_or_null<llvm::ConstantInt>(pv);
            if(!ci || ci->getType() != cond->getType()) {
                diagnostics.report(Stage::Codegen, pat->loc, "Switch case must be a constant of the target type");
            } else if(!seen.insert(ci->getSExtValue()).second) {
                diagnostics.report(Stage::Codegen, pat->loc, "Duplicate switch case value");
            } else {
                case_consts[i].push_back(ci);
                ++total_cases;
            }
        }
    }

    llvm::SwitchInst* sw = builder.CreateSwitch(cond, default_bb, total_cases);
    for(std::size_t i = 0; i < stmt.cases.size(); ++i) {
        for(llvm::ConstantInt* ci : case_consts[i]) {
            sw->addCase(ci, case_bbs[i]);
        }
    }

    for(std::size_t i = 0; i < stmt.cases.size(); ++i) {
        builder.SetInsertPoint(case_bbs[i]);
        gen_block(stmt.cases[i].body, true);
        if(!builder.GetInsertBlock()->getTerminator()) {
            builder.CreateBr(merge_bb);
        }
    }

    if(merge_bb->use_empty()) {
        merge_bb->eraseFromParent();
    } else {
        builder.SetInsertPoint(merge_bb);
    }
}

// --- Expressions ---
llvm::Value* Codegen::gen_expr(const ast::Expr& expr) {
    if(auto* lit  = dynamic_cast<const ast::LiteralExpr*>(&expr))      return gen_literal(*lit);
    if(auto* var  = dynamic_cast<const ast::VarExpr*>(&expr))          return gen_var(*var);
    if(auto* un   = dynamic_cast<const ast::UnaryExpr*>(&expr))        return gen_unary(*un);
    if(auto* bin  = dynamic_cast<const ast::BinaryExpr*>(&expr))       return gen_binary(*bin);
    if(auto* call = dynamic_cast<const ast::CallExpr*>(&expr))         return gen_call(*call);
    if(auto* cast = dynamic_cast<const ast::CastExpr*>(&expr))         return gen_cast(*cast);
    if(auto* sz   = dynamic_cast<const ast::SizeofExpr*>(&expr))       return gen_sizeof(*sz);

    if(auto* arr  = dynamic_cast<const ast::ArrayLiteralExpr*>(&expr)) return gen_array_literal(*arr);
    if(auto* idx  = dynamic_cast<const ast::IndexExpr*>(&expr))        return gen_index(*idx);
    if(auto* st   = dynamic_cast<const ast::StructInitExpr*>(&expr))   return gen_struct_init(*st);
    if(auto* mem  = dynamic_cast<const ast::MemberExpr*>(&expr))       return gen_member(*mem);

    diagnostics.report(Stage::Codegen, expr.loc, "unhandled expression kind", Severity::Error);
    return nullptr;
}

llvm::Value* Codegen::gen_expr_or_fallback(const ast::Expr& expr, llvm::Type* fallback_t) {
    if(llvm::Value* v = gen_expr(expr)) return v;
    diagnostics.report(Stage::Codegen, expr.loc,
        "internal: expression produced no value", Severity::Error);
    return fallback_t ? llvm::Constant::getNullValue(fallback_t)
                      : llvm::UndefValue::get(builder.getInt64Ty());
}

llvm::Value* Codegen::gen_literal(const ast::LiteralExpr& expr) {
    if(holds_alternative<std::nullptr_t>(expr.value)) {
        return llvm::ConstantPointerNull::get(llvm::PointerType::getUnqual(context));
    }
    if(auto* b = get_if<bool>(&expr.value)) {
        return builder.getInt1(*b);
    }
    if(auto* c = get_if<char>(&expr.value)) {
        return builder.getInt8(static_cast<uint8_t>(*c));
    }
    if(auto* s = get_if<string>(&expr.value)) {
        return builder.CreateGlobalString(*s, "str", 0, module.get());
    }
    if(auto* i = get_if<int64_t>(&expr.value)) {
        auto* concrete = expr.type ? to_llvm_type(expr.type) : builder.getInt64Ty();
        return llvm::ConstantInt::get(concrete, static_cast<uint64_t>(*i), true);
    }
    if(auto* f = get_if<double>(&expr.value)) {
        bool is_f32 = expr.type && expr.type->kind == ast::TypeKind::Float32;
        return is_f32 ? llvm::ConstantFP::get(builder.getFloatTy(), static_cast<float>(*f))
                      : llvm::ConstantFP::get(builder.getDoubleTy(), *f);
    }
    return nullptr;
}

llvm::Value* Codegen::gen_var(const ast::VarExpr& expr) {
    if(auto pos = expr.name.rfind("::"); pos != std::string::npos) {
        std::string enum_name = expr.name.substr(0, pos);
        std::string var_name = expr.name.substr(pos + 2);
        if(auto eit = enum_values.find(enum_name); eit != enum_values.end()) {
            if(auto vit = eit->second.find(var_name); vit != eit->second.end()) {
                return builder.getInt64(vit->second);
            }
        }
    }

    if(auto* slot = lookup_local(expr.name)) {
        if(slot->is_ref) {
            llvm::Value* ref_ptr = builder.CreateLoad(slot->type, slot->alloca, expr.name + "_ptr");
            return builder.CreateLoad(slot->pointee_type, ref_ptr, expr.name);
        }
        return builder.CreateLoad(slot->type, slot->alloca, expr.name);
    }
    if(auto it = globals.find(expr.name); it != globals.end()) {
        return builder.CreateLoad(it->second->getValueType(), it->second, expr.name);
    }
    if(auto fit = funcs.find(expr.name); fit != funcs.end()) {
        if(llvm::Function* fn = module->getFunction(fit->second.mangled_name)) {
            return fn;
        }
    }

    diagnostics.report(
        Stage::Codegen,
        expr.loc,
        "gen_var: unknown variable '" + expr.name + "'",
        Severity::Error
    );
    return nullptr;
}

llvm::Value* Codegen::gen_unary(const ast::UnaryExpr& expr) {
    if(expr.op == TokenType::Ampersand) {
        return get_lvalue_ptr(*expr.operand);
    }

    if(expr.op == TokenType::PlusPlus || expr.op == TokenType::MinusMinus) {
        llvm::Value* ptr = get_lvalue_ptr(*expr.operand);
        if(!ptr) return nullptr;
        llvm::Type* ty = to_llvm_type(expr.type);
        llvm::Value* old_val = builder.CreateLoad(ty, ptr, "incold");
        bool is_inc = (expr.op == TokenType::PlusPlus);
        llvm::Value* new_val = nullptr;

        if(ty->isFloatingPointTy()) {
            llvm::Value* one = llvm::ConstantFP::get(ty, 1.0);
            new_val = is_inc ? builder.CreateFAdd(old_val, one, "finc")
                            : builder.CreateFSub(old_val, one, "fdec");
        } else {
            llvm::Value* one = llvm::ConstantInt::get(ty, 1);
            new_val = is_inc ? builder.CreateAdd(old_val, one, "inc")
                            : builder.CreateSub(old_val, one, "dec");
        }
        builder.CreateStore(new_val, ptr);
        return expr.is_postfix ? old_val : new_val;
    }

    llvm::Value* val = gen_expr(*expr.operand);
    if(!val) return nullptr;

    switch (expr.op) {
        case TokenType::Ampersand:
            return get_lvalue_ptr(*expr.operand);
        case TokenType::Minus:
            return val->getType()->isFloatingPointTy()
                ? builder.CreateFNeg(val, "fnegtmp")
                : builder.CreateNeg(val, "negtmp");
        case TokenType::Bang:
            return builder.CreateNot(val, "nottmp");
        case TokenType::Star:
            return builder.CreateLoad(to_llvm_type(expr.type), val, "deref");
        default:
            return nullptr;
    }
}

llvm::Value* Codegen::gen_logical(const ast::BinaryExpr& expr, llvm::Value* lhs) {
    const bool is_and = expr.op == TokenType::AmpersandAmpersand;
    if(auto* constant = llvm::dyn_cast<llvm::ConstantInt>(lhs)) {
        return (constant->isOne() == is_and) ? gen_expr(*expr.right) : lhs;
    }
    auto* lhs_end = builder.GetInsertBlock();
    if(!lhs_end) {
        diagnostics.report(Stage::Codegen, expr.loc, "Global initializer requires a constant expression");
        return nullptr;
    }
    auto* rhs_block = llvm::BasicBlock::Create(context, "logical.rhs", lhs_end->getParent());
    auto* merge = llvm::BasicBlock::Create(context, "logical.end", lhs_end->getParent());
    builder.CreateCondBr(lhs, is_and ? rhs_block : merge, is_and ? merge : rhs_block);
    builder.SetInsertPoint(rhs_block);
    auto* rhs = gen_expr_or_fallback(*expr.right, builder.getInt1Ty());
    auto* rhs_end = builder.GetInsertBlock();
    builder.CreateBr(merge);
    builder.SetInsertPoint(merge);
    auto* result = builder.CreatePHI(builder.getInt1Ty(), 2, "logic");
    result->addIncoming(builder.getInt1(!is_and), lhs_end);
    result->addIncoming(rhs, rhs_end);
    return result;
}

llvm::Value* Codegen::gen_binary(const ast::BinaryExpr& expr) {
    llvm::Value* lhs = gen_expr(*expr.left);
    if(!lhs) return nullptr;
    if(expr.op == TokenType::AmpersandAmpersand || expr.op == TokenType::PipePipe) {
        return gen_logical(expr, lhs);
    }
    llvm::Value* rhs = gen_expr(*expr.right);
    if(!rhs) return nullptr;

    // Char and string concatenation
    if(expr.op == TokenType::Plus && expr.type && expr.type->kind == ast::TypeKind::Str) {
        auto* ptr_ty = llvm::PointerType::getUnqual(context);
        auto* i64_ty = llvm::Type::getInt64Ty(context);
        auto* i8_ty  = llvm::Type::getInt8Ty(context);
        auto* arr2_ty = llvm::ArrayType::get(i8_ty, 2);

        auto char_to_cstr = [&](llvm::Value* v, const char* name) -> llvm::Value* {
            if(!v->getType()->isIntegerTy(8)) return v;
            llvm::Function* fn = builder.GetInsertBlock()->getParent();
            llvm::AllocaInst* tmp = create_entry_alloca(fn, name, arr2_ty);
            llvm::Value* p0 = builder.CreateConstInBoundsGEP2_64(arr2_ty, tmp, 0, 0);
            llvm::Value* p1 = builder.CreateConstInBoundsGEP2_64(arr2_ty, tmp, 0, 1);
            builder.CreateStore(v, p0);
            builder.CreateStore(llvm::ConstantInt::get(i8_ty, 0), p1);
            return p0;
        };

        llvm::Value* s1 = char_to_cstr(lhs, "cstr_l");
        llvm::Value* s2 = char_to_cstr(rhs, "cstr_r");

        auto strlen_fn = module->getOrInsertFunction("strlen", llvm::FunctionType::get(i64_ty, {ptr_ty}, false));
        auto malloc_fn = module->getOrInsertFunction("malloc", llvm::FunctionType::get(ptr_ty, {i64_ty}, false));
        auto memcpy_fn = module->getOrInsertFunction("memcpy", llvm::FunctionType::get(ptr_ty, {ptr_ty, ptr_ty, i64_ty}, false));

        llvm::Value* len1 = builder.CreateCall(strlen_fn, {s1}, "len1");
        llvm::Value* len2 = builder.CreateCall(strlen_fn, {s2}, "len2");
        llvm::Value* total_len = builder.CreateAdd(len1, len2, "totlen");
        llvm::Value* alloc_size = builder.CreateAdd(total_len, llvm::ConstantInt::get(i64_ty, 1), "allocsz");

        llvm::Value* buf = builder.CreateCall(malloc_fn, {alloc_size}, "strcat");
        builder.CreateCall(memcpy_fn, {buf, s1, len1});
        llvm::Value* dst2 = builder.CreateInBoundsGEP(i8_ty, buf, len1, "dst2");
        llvm::Value* len2_with_nul = builder.CreateAdd(len2, llvm::ConstantInt::get(i64_ty, 1), "len2nul");
        builder.CreateCall(memcpy_fn, {dst2, s2, len2_with_nul});
        return buf;
    }

    // String equality / inequality via strcmp
    if((expr.op == TokenType::EqualEqual || expr.op == TokenType::BangEqual) &&
        expr.left->type && expr.left->type->kind == ast::TypeKind::Str) {
        auto* ptr_ty = llvm::PointerType::getUnqual(context);
        auto* i32_ty = llvm::Type::getInt32Ty(context);
        auto strcmp_fn = module->getOrInsertFunction("strcmp", llvm::FunctionType::get(i32_ty, {ptr_ty, ptr_ty}, false));

        llvm::Value* cmp = builder.CreateCall(strcmp_fn, {lhs, rhs}, "strcmp");
        llvm::Value* zero = llvm::ConstantInt::get(i32_ty, 0);
        return (expr.op == TokenType::EqualEqual)
            ? builder.CreateICmpEQ(cmp, zero, "streq")
            : builder.CreateICmpNE(cmp, zero, "strne");
    }

    if(!lhs->getType()->isIntegerTy() && !lhs->getType()->isFloatingPointTy() && !lhs->getType()->isPointerTy()) {
        diagnostics.report(
            Stage::Codegen,
            expr.loc,
            "binary operator on unsupported operand type",
            Severity::Error
        );
        return nullptr;
    }

    if(lhs->getType() != rhs->getType()) {
        // Equality allows numeric value widening, unlike most binary operators.
        auto* lt = lhs->getType();
        auto* rt = rhs->getType();
        if((lt->isIntegerTy() && rt->isIntegerTy() && lt->getIntegerBitWidth() < rt->getIntegerBitWidth()) ||
           (lt->isFloatTy() && rt->isDoubleTy())) {
            lhs = coerce_value(lhs, rt, expr.loc);
        } else {
            rhs = coerce_value(rhs, lt, expr.loc);
        }
        if(!lhs || !rhs) return nullptr;
    }
    bool is_float = lhs->getType()->isFloatingPointTy();
    switch (expr.op) {
        case TokenType::Plus:                   return is_float ? builder.CreateFAdd(lhs, rhs, "fadd") : builder.CreateAdd(lhs, rhs, "add");
        case TokenType::Minus:                  return is_float ? builder.CreateFSub(lhs, rhs, "fsub") : builder.CreateSub(lhs, rhs, "sub");
        case TokenType::Star:                   return is_float ? builder.CreateFMul(lhs, rhs, "fmul") : builder.CreateMul(lhs, rhs, "mul");
        case TokenType::Slash:                  return is_float ? builder.CreateFDiv(lhs, rhs, "fdiv") : builder.CreateSDiv(lhs, rhs, "sdiv");
        case TokenType::Percent:                return builder.CreateSRem(lhs, rhs, "srem");
        case TokenType::Less:                   return is_float ? builder.CreateFCmpOLT(lhs, rhs, "fcmp") : builder.CreateICmpSLT(lhs, rhs, "icmp");
        case TokenType::LessEqual:              return is_float ? builder.CreateFCmpOLE(lhs, rhs, "fcmp") : builder.CreateICmpSLE(lhs, rhs, "icmp");
        case TokenType::Greater:                return is_float ? builder.CreateFCmpOGT(lhs, rhs, "fcmp") : builder.CreateICmpSGT(lhs, rhs, "icmp");
        case TokenType::GreaterEqual:           return is_float ? builder.CreateFCmpOGE(lhs, rhs, "fcmp") : builder.CreateICmpSGE(lhs, rhs, "icmp");
        case TokenType::EqualEqual:             return is_float ? builder.CreateFCmpOEQ(lhs, rhs, "fcmp") : builder.CreateICmpEQ(lhs, rhs, "icmp");
        case TokenType::BangEqual:              return is_float ? builder.CreateFCmpONE(lhs, rhs, "fcmp") : builder.CreateICmpNE(lhs, rhs, "icmp");
        default: return nullptr;
    }
}

llvm::Value* Codegen::gen_call(const ast::CallExpr& expr) {
    if(expr.resolved_cast) return gen_cast(*expr.resolved_cast);
    // Direct call by function name
    if(auto* callee_var = dynamic_cast<const ast::VarExpr*>(expr.callee.get())) {
        if(auto fit = funcs.find(callee_var->name); fit != funcs.end()) {
            const auto& meta = fit->second;
            if(llvm::Function* callee = module->getFunction(meta.mangled_name)) {
                vector<llvm::Value*> args;
                args.reserve(callee->arg_size());

                llvm::AllocaInst* sret_slot = nullptr;
                if(meta.sret_type) {
                    sret_slot = create_entry_alloca(
                        builder.GetInsertBlock()->getParent(), "sret.tmp", meta.sret_type);
                    args.push_back(sret_slot);
                }

                for(std::size_t i = 0; i < expr.args.size(); ++i) {
                    bool is_ref = (i < meta.ref_params.size() && meta.ref_params[i]);
                    llvm::Value* a = nullptr;
                    if(is_ref) {
                        a = get_lvalue_ptr(*expr.args[i]);
                        if(!a && meta.const_receiver && i == 0) {
                            // Only read-only method receivers can be temporaries.
                            auto* rval = gen_expr(*expr.args[i]);
                            if(rval) {
                                auto* tmp = create_entry_alloca(builder.GetInsertBlock()->getParent(),
                                                                "ref.tmp", rval->getType());
                                builder.CreateStore(rval, tmp);
                                a = tmp;
                            }
                        }
                    } else {
                        a = gen_expr(*expr.args[i]);
                        const auto param_index = i + (meta.sret_type ? 1 : 0);
                        if(param_index < callee->arg_size()) {
                            a = coerce_value(a, callee->getFunctionType()->getParamType(param_index), expr.args[i]->loc);
                        } else if(a && callee->isVarArg()) {
                            // C default argument promotions for trailing variadic values.
                            auto* ty = a->getType();
                            if(ty->isFloatTy()) a = builder.CreateFPExt(a, builder.getDoubleTy(), "vararg.fp");
                            else if(ty->isIntegerTy(1)) a = builder.CreateZExt(a, builder.getInt32Ty(), "vararg.bool");
                            else if(ty->isIntegerTy() && ty->getIntegerBitWidth() < 32)
                                a = builder.CreateSExt(a, builder.getInt32Ty(), "vararg.int");
                        }
                    }

                    if(!a) {
                        diagnostics.report(Stage::Codegen, expr.loc,
                            "internal: call argument produced no value", Severity::Error);
                        return nullptr;
                    }
                    args.push_back(a);
                }

                // Fill in omitted trailing default arguments
                std::size_t param_offset = meta.sret_type ? 1 : 0;
                for(std::size_t i = expr.args.size(); i < meta.default_inits.size(); ++i) {
                    if(!meta.default_inits[i]) {
                        diagnostics.report(Stage::Codegen, expr.loc,
                            "internal: missing default argument value", Severity::Error);
                        return nullptr;
                    }
                    llvm::Value* def_val = gen_expr(*meta.default_inits[i]);
                    if(!def_val) {
                        diagnostics.report(Stage::Codegen, expr.loc,
                            "internal: default argument produced no value", Severity::Error);
                        return nullptr;
                    }
                    llvm::Type* param_ty = callee->getFunctionType()->getParamType(i + param_offset);
                    if(auto* converted = coerce_value(def_val, param_ty, expr.loc)) args.push_back(converted);
                    else return nullptr;
                }

                if(meta.sret_type) {
                    builder.CreateCall(callee, args);
                    return builder.CreateLoad(meta.sret_type, sret_slot, "sret.val");
                }

                return callee->getReturnType()->isVoidTy()
                    ? builder.CreateCall(callee, args)
                    : builder.CreateCall(callee, args, "calltmp");
            }
        }
    }

    // Indirect call via function pointer
    llvm::Value* fn_ptr = gen_expr(*expr.callee);
    if(!fn_ptr || !expr.callee->type || expr.callee->type->kind != ast::TypeKind::Func) {
        diagnostics.report(Stage::Codegen, expr.callee->loc,
            "internal: invalid indirect call target", Severity::Error);
        return nullptr;
    }

    const auto& fn_ast = expr.callee->type;
    vector<llvm::Type*> param_tys;
    vector<llvm::Value*> args;
    param_tys.reserve(fn_ast->param_types.size());
    args.reserve(expr.args.size());

    if(expr.args.size() != fn_ast->param_types.size()) {
        diagnostics.report(Stage::Codegen, expr.loc, "Unexpected number of indirect call arguments");
        return nullptr;
    }
    for(std::size_t i = 0; i < fn_ast->param_types.size(); ++i) {
        param_tys.push_back(to_llvm_type(fn_ast->param_types[i]));
        bool is_ref = fn_ast->param_types[i]->kind == ast::TypeKind::Ref;
        llvm::Value* a = is_ref
            ? get_lvalue_ptr(*expr.args[i])
            : coerce_value(gen_expr(*expr.args[i]), param_tys.back(), expr.args[i]->loc);

        if(!a) {
            diagnostics.report(Stage::Codegen, expr.loc,
                "internal: indirect call argument produced no value", Severity::Error);
            return nullptr;
        }
        args.push_back(a);
    }

    llvm::Type* ret_ty = to_llvm_type(fn_ast->inner);
    auto* fn_type = llvm::FunctionType::get(ret_ty, param_tys, false);
    return ret_ty->isVoidTy()
        ? builder.CreateCall(fn_type, fn_ptr, args)
        : builder.CreateCall(fn_type, fn_ptr, args, "icalltmp");
}

llvm::Value* Codegen::gen_cast(const ast::CastExpr& expr) {
    llvm::Value* val = gen_expr(*expr.expr);
    if(!val || !expr.target_type || !expr.expr->type) return nullptr;

    using enum ast::TypeKind;
    ast::TypeKind src_k = expr.expr->type->kind;
    ast::TypeKind dst_k = expr.target_type->kind;
    llvm::Type* dst_ty = to_llvm_type(expr.target_type);

    if(ast::same_type(expr.target_type, expr.expr->type)) {
        return val;
    }

    // Any scalar to str
    if(dst_k == Str && src_k != Ptr) {
        auto* ptr_ty = llvm::PointerType::getUnqual(context);
        auto* i64_ty = llvm::Type::getInt64Ty(context);
        auto* i32_ty = llvm::Type::getInt32Ty(context);

        if(src_k == Bool) {
            llvm::Value* t_str = builder.CreateGlobalString("true", "btrue");
            llvm::Value* f_str = builder.CreateGlobalString("false", "bfalse");
            return builder.CreateSelect(val, t_str, f_str, "boolstr");
        }

        auto malloc_fn = module->getOrInsertFunction("malloc", llvm::FunctionType::get(ptr_ty, {i64_ty}, false));
        auto snprintf_fn = module->getOrInsertFunction(
            "snprintf", llvm::FunctionType::get(i32_ty, {ptr_ty, i64_ty, ptr_ty}, true)
        );

        llvm::Value* buf = builder.CreateCall(malloc_fn, {llvm::ConstantInt::get(i64_ty, 32)}, "castbuf");
        llvm::Value* cap = llvm::ConstantInt::get(i64_ty, 32);

        if(src_k == Int64) {
            llvm::Value* fmt = builder.CreateGlobalString("%lld", "fmt_i64");
            builder.CreateCall(snprintf_fn, {buf, cap, fmt, val});
        } else if(src_k == Int8 || src_k == Int16 || src_k == Int32) {
            llvm::Value* ext = val->getType() == i32_ty ? val : builder.CreateSExt(val, i32_ty, "inti32");
            llvm::Value* fmt = builder.CreateGlobalString("%d", "fmt_i32");
            builder.CreateCall(snprintf_fn, {buf, cap, fmt, ext});
        } else if(src_k == Char) {
            llvm::Value* fmt = builder.CreateGlobalString("%c", "fmt_char");
            llvm::Value* ext = builder.CreateSExt(val, i32_ty, "chari32");
            builder.CreateCall(snprintf_fn, {buf, cap, fmt, ext});
        } else if(src_k == Float32 || src_k == Float64) {
            llvm::Value* dbl = (src_k == Float32)
                ? builder.CreateFPExt(val, llvm::Type::getDoubleTy(context), "fpext")
                : val;
            llvm::Value* fmt = builder.CreateGlobalString("%g", "fmt_f64");
            builder.CreateCall(snprintf_fn, {buf, cap, fmt, dbl});
        }
        return buf;
    }

    // to bool
    if(dst_k == Bool) {
        if(val->getType()->isFloatingPointTy()) {
            return builder.CreateFCmpONE(val, llvm::ConstantFP::get(val->getType(), 0.0), "fbool");
        }
        if(val->getType()->isPointerTy()) {
            return builder.CreateIsNotNull(val, "pbool");
        }
        return builder.CreateICmpNE(val, llvm::ConstantInt::get(val->getType(), 0), "ibool");
    }

    // Pointer / Str to Pointer / Str or Int to Pointer
    bool dst_ptr = (dst_k == Ptr || dst_k == Str);
    bool src_ptr = (src_k == Ptr || src_k == Str);
    if(dst_ptr && src_ptr) return val;
    if(dst_ptr && val->getType()->isIntegerTy()) return builder.CreateIntToPtr(val, dst_ty, "inttoptr");
    if(src_ptr && dst_ty->isIntegerTy()) return builder.CreatePtrToInt(val, dst_ty, "ptrtoint");


    // Numeric to Numeric
    bool src_fp = val->getType()->isFloatingPointTy();
    bool dst_fp = dst_ty->isFloatingPointTy();

    if(src_fp && dst_fp) {
        return (src_k == Float32)
            ? builder.CreateFPExt(val, dst_ty, "fpext")
            : builder.CreateFPTrunc(val, dst_ty, "fptrunc");
    }
    if(src_fp && !dst_fp) {
        return builder.CreateFPToSI(val, dst_ty, "fptosi");
    }
    if(!src_fp && dst_fp) {
        if(src_k == Bool) {
            val = builder.CreateZExt(val, llvm::Type::getInt64Ty(context), "boolzext");
        }
        return builder.CreateSIToFP(val, dst_ty, "sitofp");
    }

    // Integer to Integer (including Bool and Char)
    unsigned src_bits = val->getType()->getIntegerBitWidth();
    unsigned dst_bits = dst_ty->getIntegerBitWidth();
    if(src_bits < dst_bits) {
        return (src_k == Bool)
            ? builder.CreateZExt(val, dst_ty, "zext")
            : builder.CreateSExt(val, dst_ty, "sext");
    }
    if(src_bits > dst_bits) {
        return builder.CreateTrunc(val, dst_ty, "trunc");
    }
    return val;
}

llvm::Value* Codegen::gen_sizeof(const ast::SizeofExpr& expr) {
    llvm::Type* ty = to_llvm_type(expr.target_type);
    uint64_t bytes = module->getDataLayout().getTypeAllocSize(ty);
    return builder.getInt64(static_cast<int64_t>(bytes));
}

llvm::Value* Codegen::gen_array_literal(const ast::ArrayLiteralExpr& expr) {
    llvm::Function* func = builder.GetInsertBlock()->getParent();
    llvm::Type* arr_ty = to_llvm_type(expr.type);
    llvm::AllocaInst* tmp_alloca = create_entry_alloca(func, "arrtmp", arr_ty);

    for(std::size_t i = 0; i < expr.elements.size(); ++i) {
        llvm::Value* elem_val = gen_expr(*expr.elements[i]);
        if(!elem_val) {
            diagnostics.report(Stage::Codegen, expr.elements[i]->loc,
                "internal: array element produced no value", Severity::Error);
            return nullptr;
        }
        llvm::Value* elem_ptr = builder.CreateGEP(
            arr_ty, tmp_alloca, {builder.getInt64(0), builder.getInt64(i)}, "arrinit"
        );
        auto* elem_ty = to_llvm_type(expr.type->inner);
        if(auto* converted = coerce_value(elem_val, elem_ty, expr.elements[i]->loc)) builder.CreateStore(converted, elem_ptr);
        else return nullptr;
    }
    return builder.CreateLoad(arr_ty, tmp_alloca, "arrval");
}

llvm::Value* Codegen::gen_index(const ast::IndexExpr& expr) {
    llvm::Value* ptr = get_lvalue_ptr(expr);
    if(!ptr) {
        diagnostics.report(Stage::Codegen, expr.loc,
            "internal: invalid array index target", Severity::Error);
        return nullptr;
    }
    return builder.CreateLoad(to_llvm_type(expr.type), ptr, "idxval");
}

llvm::Value* Codegen::gen_struct_init(const ast::StructInitExpr& expr) {
    llvm::Function* func = builder.GetInsertBlock()->getParent();
    llvm::Type* struct_ty = to_llvm_type(expr.type);
    llvm::AllocaInst* tmp_alloca = create_entry_alloca(func, "structtmp", struct_ty);

    const auto& field_map = struct_field_indices[expr.struct_name];
    for(const auto& f : expr.fields) {
        unsigned field_idx = field_map.at(f.name);
        llvm::Value* val = gen_expr(*f.value);
        if(!val) {
            diagnostics.report(Stage::Codegen, f.loc,
                "internal: struct field initializer produced no value", Severity::Error);
            return nullptr;
        }
        llvm::Value* field_ptr = builder.CreateStructGEP(struct_ty, tmp_alloca, field_idx, f.name + "_init");
        auto* field_ty = llvm::cast<llvm::StructType>(struct_ty)->getElementType(field_idx);
        if(auto* converted = coerce_value(val, field_ty, f.loc)) builder.CreateStore(converted, field_ptr);
        else return nullptr;
    }
    return builder.CreateLoad(struct_ty, tmp_alloca, "structval");
}

llvm::Value* Codegen::gen_member(const ast::MemberExpr& expr) {
    if(llvm::Value* ptr = get_lvalue_ptr(expr)) {
        return builder.CreateLoad(to_llvm_type(expr.type), ptr, expr.member);
    }

    // Rvalue struct member access
    llvm::Value* obj_val = gen_expr(*expr.object);
    if(!obj_val || !obj_val->getType()->isStructTy()) {
        diagnostics.report(Stage::Codegen, expr.loc,
            "internal: invalid struct member target", Severity::Error);
        return nullptr;
    }
    return builder.CreateExtractValue(obj_val, {expr.field_index}, expr.member);
}

// --- Codegen ---
void Codegen::generate(const ast::Program& program, const vector<const ast::Program*>& imports) {
    // Register enums
    for(const auto* imp : imports) {
        for(const auto& ed : imp->enums) {
            for(const auto& v : ed.variants) {
                enum_values[ed.name][v.name] = v.value;
            }
        }
    }
    for(const auto& ed : program.enums) {
        for(const auto& v : ed.variants) {
            enum_values[ed.name][v.name] = v.value;
        }
    }

    // Register struct types (imported + local)
    auto register_struct = [&](const ast::StructDecl& s) {
        if(!s.type_params.empty() || struct_types.contains(s.name)) return;
        struct_types[s.name] = llvm::StructType::create(context, Mangler::mangle_struct(s.name, scope_path));
        unsigned idx = 0;
        for(const auto& f : s.fields) {
            struct_field_indices[s.name][f.name] = idx++;
        }
    };
    auto populate_struct = [&](const ast::StructDecl& s) {
        if(!s.type_params.empty()) return;
        vector<llvm::Type*> field_tys;
        field_tys.reserve(s.fields.size());
        for(const auto& f : s.fields) {
            field_tys.push_back(to_llvm_type(f.type));
        }
        struct_types[s.name]->setBody(field_tys, false);
    };

    for(const auto* imp : imports) {
        for(const auto& s : imp->structs) register_struct(s);
    }
    for(const auto& s : program.structs) register_struct(s);

    for(const auto* imp : imports) {
        for(const auto& s : imp->structs) populate_struct(s);
    }
    for(const auto& s : program.structs) populate_struct(s);

    // Declare imported functions & globals as external symbols
    for(const auto* imp : imports) {
        for(const auto& func : imp->functions) {
            if(func.type_params.empty() && !funcs.contains(func.name)) declare_func(func);
        }
        for(const auto& g : imp->globals) {
            if(globals.contains(g.name)) continue;
            llvm::Type* llvm_t = to_llvm_type(g.type);
            string mangled = Mangler::mangle_global(g.name, scope_path);
            auto* gv = new llvm::GlobalVariable(
                *module, llvm_t, g.is_const, llvm::GlobalValue::ExternalLinkage, nullptr, mangled
            );
            globals[g.name] = gv;
        }
    }

    // Declare local functions, define local globals, and generate local function bodies
    for(const auto& func : program.functions) {
        if(func.type_params.empty()) declare_func(func);
    }
    for(const auto& global : program.globals) gen_global(global);
    for(const auto& func : program.functions) {
        if(func.type_params.empty()) gen_func(func);
    }
}
void Codegen::print_ir() const {
    module->print(llvm::outs(), nullptr);
}
bool Codegen::write_ir_to_file(const string& filename) const {
    std::error_code ec;
    llvm::raw_fd_ostream out(filename, ec);
    if(ec) return false;
    module->print(out, nullptr);
    return true;
}

}
