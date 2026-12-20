#ifdef LANG_DEBUG
#include <iostream>
#endif

#include <algorithm>
#include <charconv>
#include <limits>
#include <stdexcept>

#include "lexer.hpp"
#include "parser.hpp"
#include "config.hpp"

using std::vector;
using std::unique_ptr;
using std::make_unique;

using std::string;
using std::string_view;

using std::move;
using std::stod;

namespace lang {

// --- Internal Helpers ---
namespace {
    ast::Type named_pointer_type(const ast::Expr* expr) {
        std::size_t levels = 0;
        while(auto* unary = dynamic_cast<const ast::UnaryExpr*>(expr)) {
            if(unary->op != TokenType::Star) return nullptr;
            expr = unary->operand.get();
            ++levels;
        }
        const auto* name = dynamic_cast<const ast::VarExpr*>(expr);
        if(!name || levels == 0) return nullptr;
        auto type = ast::make_custom(name->name);
        while(levels > 0) {
            type = ast::make_ptr(std::move(type));
            --levels;
        }
        return type;
    }

    int64_t integer_literal(const Token& token, DiagnosticEngine& diagnostics, bool negative = false) {
        uint64_t magnitude = 0;
        const auto first = token.name.data();
        const auto last = first + token.name.size();
        const auto result = std::from_chars(first, last, magnitude);
        constexpr auto signed_max = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
        if(result.ec != std::errc{} || result.ptr != last || magnitude > signed_max + negative) {
            diagnostics.report(Stage::Parser, token.location, "Integer literal is outside the range of 'int'");
            return 0;
        }
        if(negative && magnitude == signed_max + 1) return std::numeric_limits<int64_t>::min();
        const auto value = static_cast<int64_t>(magnitude);
        return negative ? -value : value;
    }

    char unescape_seq(char c) {
        switch (c) {
            case 'n':  return '\n';
            case 't':  return '\t';
            case 'r':  return '\r';
            case '\\': return '\\';
            case '\'': return '\'';
            case '"':  return '"';
            case '0':  return '\0';
            default:   return c;
        }
    }

    char unescape_char(string_view raw) {
        if(raw.size() >= 4 && raw[1] == '\\') return unescape_seq(raw[2]);
        return raw.size() >= 3 ? raw[1] : '\0';
    }

    string unescape_string(string_view raw) {
        if(raw.size() >= 2) raw = raw.substr(1, raw.size() - 2);
        string out;
        out.reserve(raw.size());
        for(std::size_t i = 0; i < raw.size(); ++i) {
            if(raw[i] == '\\' && i + 1 < raw.size()) {
                out += unescape_seq(raw[++i]);
            } else {
                out += raw[i];
            }
        }
        return out;
    }
}

// --- Type Parsing ---
bool Parser::has_type() const {
    if(is_primitive_token(peek().type)) return true;

    switch (peek().type) {
        case TokenType::Ampersand:  // &T
        case TokenType::Star:       // *T
        case TokenType::LBracket:   // [T]
        case TokenType::Func:       // func(...) T
            return true;
        case TokenType::Identifier:
            return peek(1).type == TokenType::Identifier ||
                   peek(1).type == TokenType::ColonColon ||
                   peek(1).type == TokenType::Less ||
                   peek(1).type == TokenType::Semicolon ||
                   peek(1).type == TokenType::LBrace ||
                   peek(1).type == TokenType::RParen ||
                   peek(1).type == TokenType::Comma;
        default:
            return false;
    }
}

bool Parser::is_cast_ahead() const {
    if(!check(TokenType::LParen)) return false;

    std::size_t offset = 1;
    while (peek(offset).type == TokenType::Star || peek(offset).type == TokenType::Ampersand) {
        ++offset;
    }

    if(is_primitive_token(peek(offset).type)) return true;

    switch (peek(offset).type) {
        case TokenType::LBracket:
        case TokenType::Func:
            return true;
        case TokenType::Identifier: {
            std::size_t end = offset + 1;
            while (peek(end).type == TokenType::ColonColon && peek(end + 1).type == TokenType::Identifier) {
                end += 2;
            }
            if(peek(end).type != TokenType::RParen) return false;
            // If either grammar could apply, leave the expression grouped. A primitive
            // type is unambiguously a cast; a named type needs a following operand
            // that cannot also be a binary operator or postfix call.
            TokenType after = peek(end + 1).type;
            return after == TokenType::Identifier ||
                   after == TokenType::IntLiteral ||
                   after == TokenType::FloatLiteral ||
                   after == TokenType::StrLiteral ||
                   after == TokenType::CharLiteral ||
                   after == TokenType::True ||
                   after == TokenType::False ||
                   after == TokenType::Null ||
                   after == TokenType::Ampersand ||
                   after == TokenType::Bang;
        }
        default:
            return false;
    }
}

ast::Type Parser::parse_type() {
    if(match(TokenType::Star))         return ast::make_ptr(parse_type());
    if(match(TokenType::Ampersand))    return ast::make_ref(parse_type());

    if(match(TokenType::LBracket)) {
        ast::Type elem_type = parse_type();
        consume(TokenType::Semicolon, "Expected ';' after array element type");
        if (check(TokenType::Identifier)) {
            string size_param(next().name);
            consume(TokenType::RBracket, "Expected ']' after array size parameter");
            return ast::make_array(move(elem_type), 0, move(size_param));
        }
        const Token& size_tok = consume(TokenType::IntLiteral, "Expected array size integer literal");
        const auto parsed = integer_literal(size_tok, diagnostics);
        if(static_cast<uint64_t>(parsed) > std::numeric_limits<std::size_t>::max()) {
            diagnostics.report(Stage::Parser, size_tok.location, "Array length exceeds the host size limit");
        }
        std::size_t size = static_cast<std::size_t>(parsed);
        consume(TokenType::RBracket, "Expected ']' after array size");
        return ast::make_array(move(elem_type), size);
    }

    if (is_primitive_token(peek().type)) { return ast::primitive_from_token(next().type); }

    if(match(TokenType::Func)) {
        consume(TokenType::LParen, "Expected '(' after 'func' in type");
        vector<ast::Type> params;
        if(!check(TokenType::RParen)) {
            do {
                params.push_back(parse_type());
            } while (match(TokenType::Comma));
        }
        consume(TokenType::RParen, "Expected ')' after function parameter types");
        ast::Type ret = has_type() ? parse_type() : ast::make_type(ast::TypeKind::Void);
        return ast::make_func(move(params), move(ret));
    }

    if(check(TokenType::Identifier)) {
        string name = parse_qualified_name();
        if (check(TokenType::Less)) {
            return ast::make_custom(move(name), parse_type_args());
        }
        return ast::make_custom(move(name));
    }

    diagnostics.report(Stage::Parser, peek().location, "Expected type name");
    return nullptr;
}

vector<string> Parser::parse_type_params() {
    vector<string> params;
    if (!match(TokenType::Less)) return params;
    do {
        const Token& tok = consume(TokenType::Identifier, "Expected generic type parameter name");
        params.emplace_back(tok.name);
    } while (match(TokenType::Comma));
    consume(TokenType::Greater, "Expected '>' after generic type parameters");
    return params;
}

vector<ast::Type> Parser::parse_type_args() {
    vector<ast::Type> args;
    consume(TokenType::Less, "Expected '<'");
    do {
        args.push_back(parse_type());
    } while (match(TokenType::Comma));
    consume(TokenType::Greater, "Expected '>' after type arguments");
    return args;
}

// Disambiguates <type> from `a < b` comparison
bool Parser::looks_like_generic_args() const {
    if (peek().type != TokenType::Less) return false;
    int depth = 0;
    std::size_t offset = 0;
    while (true) {
        TokenType tt = peek(offset).type;
        if (tt == TokenType::Eof || tt == TokenType::Semicolon ||
            tt == TokenType::LBrace || tt == TokenType::RBrace) {
            return false;
        }
        if (tt == TokenType::Less) {
            ++depth;
        } else if (tt == TokenType::Greater) {
            --depth;
            if (depth == 0) {
                TokenType after = peek(offset + 1).type;
                return after == TokenType::LParen || after == TokenType::LBrace;
            }
        }
        ++offset;
    }
}

// --- Expressions ---
unique_ptr<ast::Expr> Parser::parse_expr()        { return parse_logical_or(); }
unique_ptr<ast::Expr> Parser::parse_logical_or()  { return parse_binary<&Parser::parse_logical_and>(TokenType::PipePipe); }
unique_ptr<ast::Expr> Parser::parse_logical_and() { return parse_binary<&Parser::parse_equality>(TokenType::AmpersandAmpersand); }

unique_ptr<ast::Expr> Parser::parse_equality() {
    return parse_binary<&Parser::parse_comparison>(TokenType::EqualEqual, TokenType::BangEqual);
}

unique_ptr<ast::Expr> Parser::parse_comparison() {
    return parse_binary<&Parser::parse_term>(TokenType::Less, TokenType::LessEqual, TokenType::Greater, TokenType::GreaterEqual);
}

unique_ptr<ast::Expr> Parser::parse_term() {
    return parse_binary<&Parser::parse_factor>(TokenType::Plus, TokenType::Minus);
}

unique_ptr<ast::Expr> Parser::parse_factor() {
    return parse_binary<&Parser::parse_unary>(TokenType::Star, TokenType::Slash, TokenType::Percent);
}

unique_ptr<ast::Expr> Parser::parse_unary() {
    if(is_cast_ahead()) {
        SourceLocation loc = next().location; // consume '('
        ast::Type target = parse_type();
        consume(TokenType::RParen, "Expected ')' after cast type");
        auto operand = parse_unary();
        return make_node<ast::CastExpr>(loc, move(target), move(operand));
    }

    if(check(TokenType::Minus) && peek(1).type == TokenType::IntLiteral) {
        const auto after = peek(2).type;
        if(after != TokenType::LParen && after != TokenType::LBracket && after != TokenType::Dot &&
           after != TokenType::PlusPlus && after != TokenType::MinusMinus) {
            const auto loc = next().location;
            return make_node<ast::LiteralExpr>(loc, integer_literal(next(), diagnostics, true));
        }
    }

    if(match(TokenType::Minus, TokenType::Bang, TokenType::Star, TokenType::Ampersand,
              TokenType::PlusPlus, TokenType::MinusMinus)) {
        Token op = previous();
        auto expr = parse_unary();
        return make_node<ast::UnaryExpr>(op.location, op.type, move(expr), false);
    }
    return parse_postfix();
}

unique_ptr<ast::Expr> Parser::parse_postfix() {
    const bool grouped = check(TokenType::LParen);
    auto expr = parse_primary();
    auto pointer_cast_hint = grouped ? named_pointer_type(expr.get()) : nullptr;

    while (true) {
        if(match(TokenType::LParen)) {
            SourceLocation loc = previous().location;
            vector<unique_ptr<ast::Expr>> args;
            if(!check(TokenType::RParen)) {
                do {
                    args.push_back(parse_expr());
                } while (match(TokenType::Comma) && !is_at_end());
            }
            consume(TokenType::RParen, "Expected ')' after arguments");
            auto call = make_node<ast::CallExpr>(loc, move(expr), move(args));
            if(call->args.size() == 1) call->pointer_cast_hint = move(pointer_cast_hint);
            expr = move(call);
        } else if(match(TokenType::LBracket)) {
            SourceLocation loc = previous().location;
            auto index = parse_expr();
            consume(TokenType::RBracket, "Expected ']' after index");
            expr = make_node<ast::IndexExpr>(loc, move(expr), move(index));
        } else if(match(TokenType::Dot)) {
            SourceLocation loc = previous().location;
            const Token& member = consume(TokenType::Identifier, "Expected member name after '.'");
            expr = make_node<ast::MemberExpr>(loc, move(expr), string(member.name));
        } else if(match(TokenType::PlusPlus, TokenType::MinusMinus)) {
            Token op = previous();
            expr = make_node<ast::UnaryExpr>(op.location, op.type, move(expr), true);
        } else {
            break;
        }
        pointer_cast_hint.reset();
    }

    return expr;
}

unique_ptr<ast::Expr> Parser::parse_primary() {
    SourceLocation loc = peek().location;

    // Bool
    if(match(TokenType::True))         return make_node<ast::LiteralExpr>(loc, true);
    if(match(TokenType::False))        return make_node<ast::LiteralExpr>(loc, false);
    
    // Null
    if(match(TokenType::Null))         return make_node<ast::LiteralExpr>(previous().location, nullptr);

    // Int & Float
    if(match(TokenType::IntLiteral)) {
        return make_node<ast::LiteralExpr>(loc, integer_literal(previous(), diagnostics));
    }
    if(match(TokenType::FloatLiteral)) {
        try {
            return make_node<ast::LiteralExpr>(loc, stod(previous().name));
        } catch(const std::invalid_argument&) {
            diagnostics.report(Stage::Parser, loc, "Invalid floating-point literal");
        } catch(const std::out_of_range&) {
            diagnostics.report(Stage::Parser, loc, "Floating-point literal is outside the range of 'float'");
        }
        return make_node<ast::LiteralExpr>(loc, 0.0);
    }

    // String & Char
    if(match(TokenType::CharLiteral))  return make_node<ast::LiteralExpr>(loc, unescape_char(previous().name));
    if(match(TokenType::StrLiteral))   return make_node<ast::LiteralExpr>(loc, unescape_string(previous().name));

    if(match(TokenType::FStrStart)) {
        vector<unique_ptr<ast::Expr>> parts;

        while(!check(TokenType::FStrEnd) && !is_at_end()) {
            SourceLocation part_loc = peek().location;
            if(match(TokenType::StrLiteral)) {
                parts.push_back(make_node<ast::LiteralExpr>(part_loc, unescape_string(previous().name)));
            } else if(match(TokenType::LBrace)) {
                auto expr_node = parse_expr();
                consume(TokenType::RBrace, "Expected '}' after expression in format string");
                if(expr_node) {
                    auto member = make_node<ast::MemberExpr>(part_loc, move(expr_node), "to_str");
                    vector<unique_ptr<ast::Expr>> empty_args;
                    parts.push_back(make_node<ast::CallExpr>(part_loc, move(member), move(empty_args)));
                }
            } else {
                diagnostics.report(Stage::Parser, part_loc, "Unexpected token inside format string");
                next();
            }
        }
        consume(TokenType::FStrEnd, "Expected closing '\"' for format string");

        if(parts.empty()) {
            return make_node<ast::LiteralExpr>(loc, string(""));
        }
        unique_ptr<ast::Expr> result = move(parts[0]);
        for(std::size_t i = 1; i < parts.size(); ++i) {
            result = make_node<ast::BinaryExpr>(loc, TokenType::Plus, move(result), move(parts[i]));
        }
        return result;
    }

    if(match(TokenType::LParen)) {
        auto expr = parse_expr();
        consume(TokenType::RParen, "Expected ')' after expression");
        return expr;
    }

    // Array literal: [1, 2, 3]
    if(match(TokenType::LBracket)) {
        vector<unique_ptr<ast::Expr>> elements;
        if(!check(TokenType::RBracket)) {
            do {
                elements.push_back(parse_expr());
            } while (match(TokenType::Comma) && !check(TokenType::RBracket));
        }
        consume(TokenType::RBracket, "Expected ']' after array literal");
        return make_node<ast::ArrayLiteralExpr>(loc, move(elements));
    }

    // Sizeof
    if(match(TokenType::Sizeof)) {
        SourceLocation loc = previous().location;
        consume(TokenType::LParen, "Expected '(' after 'sizeof'");
        ast::Type target = parse_type();
        consume(TokenType::RParen, "Expected ')' after type in 'sizeof'");
        return make_node<ast::SizeofExpr>(loc, std::move(target));
    }

    // Identifier, Generic, or Struct initializer
    if(check(TokenType::Identifier)) {
        string name = parse_qualified_name();

        vector<ast::Type> type_args;
        if(looks_like_generic_args()) {
            type_args = parse_type_args();
        }

        bool is_struct_init = check(TokenType::LBrace) && (
            peek(1).type == TokenType::RBrace ||
            (peek(1).type == TokenType::Identifier && peek(2).type == TokenType::Colon)
        );

        if(is_struct_init) {
            next(); // consume '{'
            vector<ast::FieldInit> fields;
            if(!check(TokenType::RBrace)) {
                do {
                    SourceLocation f_loc = peek().location;
                    const Token& f_name = consume(TokenType::Identifier, "Expected field name");
                    consume(TokenType::Colon, "Expected ':' after field name");
                    auto val = parse_expr();
                    fields.push_back(ast::FieldInit{string(f_name.name), move(val), f_loc});
                } while (match(TokenType::Comma) && !check(TokenType::RBrace));
            }
            consume(TokenType::RBrace, "Expected '}' after struct initializer");
            return make_node<ast::StructInitExpr>(loc, move(name), move(fields), move(type_args));
        }

        if(!type_args.empty()) {
            consume(TokenType::LParen, "Expected '(' after generic type arguments");
            vector<unique_ptr<ast::Expr>> args;
            if(!check(TokenType::RParen)) {
                do {
                    args.push_back(parse_expr());
                } while (match(TokenType::Comma));
            }
            consume(TokenType::RParen, "Expected ')' after arguments");
            auto callee = make_node<ast::VarExpr>(loc, move(name));
            return make_node<ast::CallExpr>(loc, move(callee), move(args), move(type_args));
        }

        return make_node<ast::VarExpr>(loc, move(name));
    }

    diagnostics.report(Stage::Parser, loc, "Expected expression");
    next();
    return nullptr;
}

// --- Statements ---
unique_ptr<ast::Stmt> Parser::parse_stmt() {
    if(match(TokenType::Let, TokenType::Const)) {
        return make_unique<ast::VarDecl>(parse_var_decl(previous().type == TokenType::Const));
    }
    if(match(TokenType::Use))                      return make_unique<ast::UseDecl>(parse_use_decl());
    if(match(TokenType::Func))                     return make_unique<ast::FuncDecl>(parse_func_decl());
    if(match(TokenType::Return))                   return parse_return();
    if(match(TokenType::If))                       return parse_if();
    if(match(TokenType::While))                    return parse_while();
    if(match(TokenType::For))                      return parse_for();
    if(match(TokenType::Loop))                     return parse_loop();
    if(match(TokenType::Break))                    return parse_break();
    if(match(TokenType::Continue))                 return parse_continue();
    if(match(TokenType::Switch))                   return parse_switch_stmt();
    if(check(TokenType::LBrace))                   return make_unique<ast::BlockStmt>(parse_block());

    return parse_expr_stmt();
}

unique_ptr<ast::Stmt> Parser::parse_expr_stmt() {
    SourceLocation loc = peek().location;

    auto expr = parse_expr();
    if(!expr) return nullptr;

    if(match(TokenType::Equal, TokenType::PlusEqual, TokenType::MinusEqual,
              TokenType::StarEqual, TokenType::SlashEqual, TokenType::PercentEqual)) {
        Token op = previous();
        auto val = parse_expr();
        consume(TokenType::Semicolon, "Expected ';' after assignment");
        return make_node<ast::AssignStmt>(op.location, move(expr), move(val), op.type);
    }

    consume(TokenType::Semicolon, "Expected ';' after expression");
    return make_node<ast::ExprStmt>(loc, move(expr));
}


ast::BlockStmt Parser::parse_block() {
    SourceLocation loc = previous().location;
    consume(TokenType::LBrace, "Expected '{'");

    vector<unique_ptr<ast::Stmt>> stmts;
    while(!check(TokenType::RBrace) && !is_at_end()) {
        stmts.push_back(parse_stmt());
    }

    consume(TokenType::RBrace, "Expected '}' after block");

    ast::BlockStmt block(move(stmts));
    block.loc = loc; 
    return block;
}

unique_ptr<ast::Stmt> Parser::parse_return() {
    SourceLocation loc = previous().location;
    unique_ptr<ast::Expr> value = !check(TokenType::Semicolon) 
        ? parse_expr() 
        : nullptr;

    consume(TokenType::Semicolon, "Expected ';' after expression");
    return make_node<ast::ReturnStmt>(loc, move(value));
}
// if <cond> {}
unique_ptr<ast::Stmt> Parser::parse_if() {
    SourceLocation loc = previous().location;
    auto cond = parse_expr();
    ast::BlockStmt then_branch = parse_block();

    unique_ptr<ast::Stmt> else_branch = nullptr;
    if(match(TokenType::Else)) {
        else_branch = match(TokenType::If) 
            ? parse_if() 
            : make_unique<ast::BlockStmt>(parse_block());
    }
    return make_node<ast::IfStmt>(loc, move(cond), move(then_branch), move(else_branch));
}
// loop {}
unique_ptr<ast::Stmt> Parser::parse_loop() {
    SourceLocation loc = previous().location;
    ast::BlockStmt body = parse_block();
    return make_node<ast::LoopStmt>(loc, move(body));
}
// while <cond> {}
unique_ptr<ast::Stmt> Parser::parse_while() {
    SourceLocation loc = previous().location;
    auto cond = parse_expr();
    ast::BlockStmt body = parse_block();
    return make_node<ast::WhileStmt>(loc, move(cond), move(body));
}
// for i in start..end..step {}
unique_ptr<ast::Stmt> Parser::parse_for() {
    SourceLocation loc = previous().location;
    const Token& var_token = consume(TokenType::Identifier, "Expected loop variable name");
    string var_name(var_token.name);

    consume(TokenType::In, "Expected 'in' after loop variable");
    auto start = parse_expr();
    consume(TokenType::DotDot, "Expected '..' in range");
    auto end = parse_expr();

    unique_ptr<ast::Expr> step = match(TokenType::DotDot) 
        ? parse_expr() 
        : make_node<ast::LiteralExpr>(loc, int64_t{1});
    
    auto body = parse_block();
    return make_node<ast::ForStmt>(loc, move(var_name), move(start), move(end), move(step), move(body));
}

unique_ptr<ast::Stmt> Parser::parse_break() {
    SourceLocation loc = previous().location;
    consume(TokenType::Semicolon, "Expected ';' after 'break'");
    return make_node<ast::BreakStmt>(loc);
}
unique_ptr<ast::Stmt> Parser::parse_continue() {
    SourceLocation loc = previous().location;
    consume(TokenType::Semicolon, "Expected ';' after 'continue'");
    return make_node<ast::ContinueStmt>(loc);
}

std::unique_ptr<ast::Stmt> Parser::parse_switch_stmt() {
    SourceLocation loc = previous().location;
    auto target = parse_expr();
    consume(TokenType::LBrace, "Expected '{' after switch expression");

    vector<ast::SwitchCase> cases;
    while (!check(TokenType::RBrace) && !is_at_end()) {
        SourceLocation c_loc = peek().location;
        if(match(TokenType::Case)) {
            vector<unique_ptr<ast::Expr>> patterns;
            do {
                patterns.push_back(parse_expr());
            } while (match(TokenType::Comma));
            match(TokenType::Colon); // Optional ':'
            ast::BlockStmt body = parse_block();
            cases.emplace_back(move(patterns), move(body), false, c_loc);
        } else if(match(TokenType::Default)) {
            match(TokenType::Colon); // Optional ':'
            ast::BlockStmt body = parse_block();
            cases.emplace_back(vector<unique_ptr<ast::Expr>>{}, move(body), true, c_loc);
        } else {
            diagnostics.report(Stage::Parser, c_loc, "Expected 'case' or 'default' inside switch block");
            next();
        }
    }

    consume(TokenType::RBrace, "Expected '}' after switch cases");
    return make_node<ast::SwitchStmt>(loc, move(target), move(cases));
}

// --- Declarations ---
string Parser::parse_qualified_name() {
    const Token& first = consume(TokenType::Identifier, "Expected identifier");
    string name(first.name);
    while (match(TokenType::ColonColon)) {
        const Token& part = consume(TokenType::Identifier, "Expected identifier after '::'");
        name += "::" + string(part.name);
    }
    return name;
}

void Parser::parse_namespace_decl(ast::Program& program, const string& prefix) {
    string ns_name = parse_qualified_name();
    string full_prefix = prefix.empty() ? ns_name : (prefix + "::" + ns_name);

    consume(TokenType::LBrace, "Expected '{' after namespace name");
    while (!check(TokenType::RBrace) && !is_at_end()) {
        if(match(TokenType::Namespace)) {
            parse_namespace_decl(program, full_prefix);
        } else if(match(TokenType::Use)) { 
            program.uses.push_back(parse_use_decl(full_prefix));
        } else if(match(TokenType::Struct)) {
            auto s = parse_struct_decl();
            s.name = full_prefix + "::" + s.name;
            program.structs.push_back(move(s));
        } else if(match(TokenType::Extern)) {
            auto fn = parse_extern_decl();
            if(!fn.is_extern) fn.name = full_prefix + "::" + fn.name;
            program.functions.push_back(move(fn));
        } else if(match(TokenType::Func)) {
            auto fn = parse_func_decl();
            fn.name = full_prefix + "::" + fn.name;
            program.functions.push_back(move(fn));
        } else if(match(TokenType::Enum)) {
            auto ed = parse_enum_decl();
            ed.name = full_prefix + "::" + ed.name;
            program.enums.push_back(move(ed));
        } else if(match(TokenType::Let, TokenType::Const)) {
            auto g = parse_var_decl(previous().type == TokenType::Const);
            g.name = full_prefix + "::" + g.name;
            program.globals.push_back(move(g));
        } else if(match(TokenType::Extend)) {
            parse_extend_decl(program, full_prefix);
        } else if(match(TokenType::Export)) {
            program.functions.push_back(parse_export_decl());
        } else {
            diagnostics.report(Stage::Parser, peek().location, "Expected declaration inside namespace");
            next();
        }
    }
    consume(TokenType::RBrace, "Expected '}' after namespace body");
}

void Parser::parse_extend_decl(ast::Program& program, const std::string& ns_prefix) {
    std::vector<std::string> extend_type_params = parse_type_params();

    ast::Type target_type = parse_type();
    if(!ns_prefix.empty() && target_type && target_type->kind == ast::TypeKind::Custom &&
        target_type->name.find("::") == std::string::npos) {
        target_type = ast::make_custom(ns_prefix + "::" + target_type->name, target_type->type_args);
    }

    if(target_type && target_type->kind == ast::TypeKind::Array && !target_type->array_size_param.empty()) {
        if(std::find(extend_type_params.begin(), extend_type_params.end(), target_type->array_size_param) == extend_type_params.end()) {
            extend_type_params.push_back(target_type->array_size_param);
        }
    }

    bool ref_self = target_type &&
        (target_type->kind == ast::TypeKind::Custom || target_type->kind == ast::TypeKind::Array);
    ast::Type self_type = ref_self ? ast::make_ref(target_type) : target_type;

    std::string prefix = (target_type && target_type->kind == ast::TypeKind::Custom && !target_type->type_args.empty())
        ? (target_type->name + "::")
        : (ast::type_key(target_type) + "::");

    consume(TokenType::LBrace, "Expected '{' after extend target type");
    while (!check(TokenType::RBrace) && !is_at_end()) {
        bool is_const = match(TokenType::Const);
        consume(TokenType::Func, "Expected 'func' method declaration inside 'extend' block");
        ast::FuncDecl fn = parse_func_decl();
        fn.is_const = is_const;

        ast::Param self_param("self", self_type, nullptr, is_const);
        self_param.loc = fn.loc;
        fn.params.insert(fn.params.begin(), std::move(self_param));
        fn.name = prefix + fn.name;

        if(!extend_type_params.empty()) {
            std::vector<std::string> combined_params = extend_type_params;
            combined_params.insert(combined_params.end(), fn.type_params.begin(), fn.type_params.end());
            fn.type_params = std::move(combined_params);
        }

        program.functions.push_back(std::move(fn));
    }
    consume(TokenType::RBrace, "Expected '}' after extend body");
}

ast::LoadDecl Parser::parse_load_decl() {
    SourceLocation loc = previous().location;

    if(match(TokenType::StrLiteral)) {
        ast::LoadDecl decl(unescape_string(previous().name), /*is_global=*/false);
        decl.loc = loc;
        consume(TokenType::Semicolon, "Expected ';' after load path");
        return decl;
    }

    if(match(TokenType::Identifier)) {
        string mod_name(previous().name);
        while (match(TokenType::Dot)) {
            const Token& sub = consume(TokenType::Identifier, "Expected submodule name after '.'");
            mod_name += "/" + string(sub.name);
        }
        consume(TokenType::Semicolon, "Expected ';' after module name");
        ast::LoadDecl decl(move(mod_name), /*is_global=*/true);
        decl.loc = loc;
        return decl;
    }

    diagnostics.report(Stage::Parser, peek().location, "Expected file path string or module name after 'load'");
    ast::LoadDecl err_decl("", false);
    err_decl.loc = loc;
    return err_decl;
}

ast::UseDecl Parser::parse_use_decl(const string& scope_ns) {
    SourceLocation loc = previous().location;
    string path = parse_qualified_name();
    consume(TokenType::Semicolon, "Expected ';' after 'use' path");
    ast::UseDecl decl(move(path), scope_ns);
    decl.loc = loc;
    return decl;
}

ast::VarDecl Parser::parse_var_decl(bool is_const) {
    SourceLocation loc = previous().location;

    ast::Type type = has_type() 
        ? parse_type() 
        : nullptr;
    const Token& name_token = consume(TokenType::Identifier, "Expected variable name");
    string name(name_token.name);

    unique_ptr<ast::Expr> init = match(TokenType::Equal) 
        ? parse_expr() 
        : nullptr;
    consume(TokenType::Semicolon, "Expected ';' after variable declaration");

    ast::VarDecl decl(move(name), move(type), move(init), is_const);
    decl.loc = loc;
    return decl;
}

ast::Param Parser::parse_param() {
    SourceLocation loc = peek().location;

    bool is_const = match(TokenType::Const);
    ast::Type type = parse_type();
    const Token& name_token = consume(TokenType::Identifier, "Expected parameter name");
    string name(name_token.name);

    unique_ptr<ast::Expr> init = match(TokenType::Equal) 
        ? parse_expr() 
        : nullptr;

    ast::Param param(move(name), move(type), move(init), is_const);
    param.loc = loc;
    return param;
}

ast::FuncDecl Parser::parse_func_decl() {
    SourceLocation loc = previous().location;

    const Token& name_token = consume(TokenType::Identifier, "Expected function name");
    auto type_params = parse_type_params();
    string name(name_token.name);

    consume(TokenType::LParen, "Expected '(' after function name");
    vector<ast::Param> params;
    if(!check(TokenType::RParen)) {
        do {
            params.push_back(parse_param());
        } while(match(TokenType::Comma));
    }
    consume(TokenType::RParen, "Expected ')' after function parameters");

    ast::Type return_type = !check(TokenType::LBrace) 
        ? parse_type() 
        : ast::make_type(ast::TypeKind::Void);

    ast::BlockStmt body = parse_block();

    ast::FuncDecl decl(move(name), move(params), move(return_type), move(body),
                   false, false, false, move(type_params));
    decl.loc = loc;
    return decl;
}

ast::StructDecl Parser::parse_struct_decl() {
    SourceLocation loc = previous().location;
    
    const Token& name_tok = consume(TokenType::Identifier, "Expected struct name");
    auto type_params = parse_type_params();
    string name(name_tok.name);

    consume(TokenType::LBrace, "Expected '{' after struct name");
    vector<ast::StructField> fields;
    while (!check(TokenType::RBrace) && !is_at_end()) {
        const auto before = current;
        SourceLocation field_loc = peek().location;
        ast::Type field_type = parse_type();
        const Token& field_name = consume(TokenType::Identifier, "Expected field name");
        consume(TokenType::Semicolon, "Expected ';' after struct field");
        fields.push_back(ast::StructField{string(field_name.name), move(field_type), field_loc});
        if(current == before) next();
    }
    consume(TokenType::RBrace, "Expected '}' after struct fields");

    ast::StructDecl decl(move(name), move(fields), move(type_params));
    decl.loc = loc;
    return decl;
}

ast::EnumDecl Parser::parse_enum_decl() {
    SourceLocation loc = previous().location;
    const Token& name_tok = consume(TokenType::Identifier, "Expected enum name after 'enum'");
    string name(name_tok.name);

    consume(TokenType::LBrace, "Expected '{' after enum name");
    vector<ast::EnumVariant> variants;
    int64_t next_val = 0;
    bool implicit_value_available = true;

    while (!check(TokenType::RBrace) && !is_at_end()) {
        SourceLocation v_loc = peek().location;
        const Token& v_tok = consume(TokenType::Identifier, "Expected enum variant name");
        string v_name(v_tok.name);

        const bool explicit_value = match(TokenType::Equal);
        if(explicit_value) {
            const bool negative = match(TokenType::Minus);
            const Token& num_tok = consume(TokenType::IntLiteral, "Expected integer value after '=' in enum variant");
            next_val = integer_literal(num_tok, diagnostics, negative);
        } else if(!implicit_value_available) {
            diagnostics.report(Stage::Parser, v_loc, "Implicit enum value is outside the range of 'int'");
        }
        variants.emplace_back(move(v_name), next_val, explicit_value, v_loc);
        implicit_value_available = next_val < std::numeric_limits<int64_t>::max();
        if(implicit_value_available) ++next_val;

        if(!match(TokenType::Comma)) {
            break;
        }
    }

    consume(TokenType::RBrace, "Expected '}' after enum variants");
    return ast::EnumDecl(move(name), move(variants), loc);
}

ast::FuncDecl Parser::parse_extern_decl() {
    SourceLocation loc = previous().location;
    if(check(TokenType::StrLiteral)) {
        next(); // optional ABI string e.g. "C"
    }
    consume(TokenType::Func, "Expected 'func' after 'extern'");
    const Token& name_tok = consume(TokenType::Identifier, "Expected function name");
    string name(name_tok.name);

    consume(TokenType::LParen, "Expected '(' after function name");
    vector<ast::Param> params;
    bool is_variadic = false;
    if(!check(TokenType::RParen)) {
        do {
            if(match(TokenType::Ellipsis)) {
                is_variadic = true;
                break;
            }
            params.push_back(parse_param());
        } while (match(TokenType::Comma));
    }
    consume(TokenType::RParen, "Expected ')' after parameters");

    ast::Type return_type = has_type() ? parse_type() : ast::make_type(ast::TypeKind::Void);
    consume(TokenType::Semicolon, "Expected ';' after extern declaration");

    ast::FuncDecl decl(move(name), move(params), move(return_type),
                       ast::BlockStmt({}), true, is_variadic);
    decl.loc = loc;
    return decl;
}

ast::FuncDecl Parser::parse_export_decl() {
    const Token& abi_tok = consume(TokenType::StrLiteral, "Expected ABI string \"C\" after 'export'");
    if(unescape_string(abi_tok.name) != "C") {
        diagnostics.report(Stage::Parser, abi_tok.location, "Unsupported export ABI (only \"C\" is supported)");
    }
    consume(TokenType::Func, "Expected 'func' after 'export \"C\"'");
    ast::FuncDecl fn = parse_func_decl();
    fn.is_export_c = true;
    return fn;
}


// --- Entry Point ---
ast::Program Parser::parse() {
    ast::Program program;
    while (!is_at_end()) {
        if(match(TokenType::Namespace)) {
            parse_namespace_decl(program, "");
        } else if(match(TokenType::Load)) {
            program.loads.push_back(parse_load_decl());
        } else if(match(TokenType::Use)) { 
            program.uses.push_back(parse_use_decl());
        } else if(match(TokenType::Struct)) {
            program.structs.push_back(parse_struct_decl());
        } else if(match(TokenType::Func)) {
            program.functions.push_back(parse_func_decl());
        } else if(match(TokenType::Let, TokenType::Const)) {
            program.globals.push_back(parse_var_decl(previous().type == TokenType::Const));
        } else if(match(TokenType::Extern)) {
            program.functions.push_back(parse_extern_decl());
        } else if(match(TokenType::Extend)) {
            parse_extend_decl(program, "");
        } else if(match(TokenType::Export)) {
            program.functions.push_back(parse_export_decl());
        } else if (match(TokenType::Enum)) {
            program.enums.push_back(parse_enum_decl());
        } else {
            diagnostics.report(Stage::Parser, peek().location, "Expected top-level declaration ('struct', 'func', 'let', or 'const')");
            next();
        }
    }
    return program;
}

}