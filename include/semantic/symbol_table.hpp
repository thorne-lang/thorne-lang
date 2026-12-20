#ifndef SYMBOL_TABLE_HPP
#define SYMBOL_TABLE_HPP

#include <vector>
#include <string>
#include <string_view>
#include <unordered_map>
#include <cstddef>

#include "diagnostics.hpp"
#include "ast.hpp"

namespace lang {

// --- Var ---
struct VarSymbol {
    ast::Type type;
    bool is_const = false;
    SourceLocation loc;
};

// --- Func ---
struct FuncSymbol {
    std::vector<ast::Type> param_types;
    std::vector<bool> param_const;
    ast::Type return_type;
    std::size_t required_params = 0;
    bool is_variadic = false;
    bool is_extern = false;
    bool is_const = false;
    SourceLocation loc;
};

// --- Enum ---
struct EnumSymbol {
    std::string name;
    std::unordered_map<std::string, int64_t> variants;
    SourceLocation loc;
};

// --- Struct ---
struct StructFieldInfo {
    ast::Type type;
    unsigned index = 0;
};
struct StructSymbol {
    std::string name;
    std::unordered_map<std::string, StructFieldInfo> fields;
    std::vector<std::string> field_order; // Preserves declaration order
    SourceLocation loc{};
};

// --- Scope ---
struct Scope {
    std::unordered_map<std::string, VarSymbol> vars;
    std::unordered_map<std::string, FuncSymbol> funcs;
    bool is_function_boundary = false;
};

class SymbolTable {
private:
    std::vector<Scope> scopes; 
    std::unordered_map<std::string, StructSymbol> structs;
    std::unordered_map<std::string, EnumSymbol> enums;
public:
    SymbolTable() { enter_scope(); }

    void enter_scope(bool is_function = false);
    void exit_scope();
    bool at_global_scope() const { return scopes.size() == 1; }

    bool define_var(const std::string& name, VarSymbol symbol);
    const VarSymbol* lookup_var(const std::string& name) const;

    bool define_func(const std::string& name, FuncSymbol symbol);
    const FuncSymbol* lookup_func(const std::string& name) const;

    bool define_struct(const std::string& name, StructSymbol symbol) { return structs.emplace(name, std::move(symbol)).second; }
    const StructSymbol* lookup_struct(const std::string& name) const {
        auto it = structs.find(name);
        return it != structs.end() ? &it->second : nullptr;
    }

    bool define_enum(const std::string& name, EnumSymbol sym) { return enums.emplace(name, std::move(sym)).second; }
    const EnumSymbol* lookup_enum(const std::string& name) const {
        auto it = enums.find(name);
        return it != enums.end() ? &it->second : nullptr;
    }
};

}
#endif