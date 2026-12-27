#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "diagnostic.hpp"

namespace dust {

struct Type;

enum class ExprKind {
    Int,      // value
    Float,    // text
    String,   // text
    Bool,     // value
    Name,     // text
    Unary,    // text = op, args[0]
    Binary,   // text = op, args[0], args[1]
    Call,     // [receiver.]text(args), arg_names ("" for positional)
    Index,    // args[0][args[1]]
    Field,    // args[0].text
    Array,    // [a, b, c]
    Repeat,   // [args[0]; args[1]]
    Lambda,   // function(x: int) -> int: x + 1; once checked, args are the captures
};

// What a Call turned out to be. Set by the checker.
enum class Callee {
    Print, Len, Convert, Struct, Variant, Function, Extern, ListNew, ListPush, ListPop, Clone,
    AddressOf, Pointer,  // Pointer: Ptr(address) and the methods of Ptr
    Text,                // str(x)
    Builtin,             // input, hash, chr, str methods, file access
    Join,                // t.join()
    ChannelNew, Send, Receive, Close,
    Indirect,            // a call of a function value
    Asm                  // asm("...")
};

struct Function;

struct Expr {
    std::shared_ptr<Function> lambda;  // Lambda, until it has been checked
    ExprKind kind;
    Loc loc;
    std::string text;
    std::uint64_t value = 0;
    std::vector<std::unique_ptr<Expr>> args;
    std::vector<std::string> arg_names;
    std::vector<char> arg_inout;     // "inout" written before the argument
    std::vector<char> arg_take;      // "take" written before the argument
    std::unique_ptr<Expr> receiver;  // x in x.text(...)

    // Filled in by the checker.
    const Type* type = nullptr;
    std::string cname;  // C identifier of the variable or function
    Callee callee = Callee::Function;
    int tag = 0;                // Variant constructor or fieldless variant
    bool variant = false;       // Field that names a fieldless variant
    bool foreign = false;       // names another module's variable: read-only
    bool self_inout = false;    // method receiver is passed by reference
    bool spawn = false;         // "spawn f(x)": the call runs in a new thread
    bool function_ref = false;  // Name that stands for a function
};

using ExprPtr = std::unique_ptr<Expr>;

// The traits each type parameter must satisfy, in the order of the parameters.
using Bounds = std::vector<std::vector<std::string>>;

// A type as written in the source: a name, or [elem; size].
struct TypeExpr {
    Loc loc;
    std::string name;
    std::unique_ptr<TypeExpr> elem;
    ExprPtr size;
    std::vector<std::unique_ptr<TypeExpr>> args;  // name<args>, or parameters of function(...)
    bool function = false;
    std::unique_ptr<TypeExpr> result;             // function(...) -> result
};

using TypeExprPtr = std::unique_ptr<TypeExpr>;

enum class StmtKind {
    Expr,      // value
    Assign,    // target op value; declares when target is a new name
    Constant,  // constant name = value
    If,        // value, body, orelse
    While,     // value, body
    For,       // name in value..end, or name in value (end is null), body
    Return,    // value may be null
    Break,
    Continue,
    Pass,
    Match,   // value, arms
    Unsafe,  // body
};

struct Stmt;

struct Arm {
    Loc loc;
    bool wildcard = false;
    std::string variant;                // empty for an integer pattern
    std::string qualifier;              // Enum in Enum.Variant, if written
    std::uint64_t value = 0;            // integer pattern
    bool negative = false;
    std::vector<std::string> bindings;  // "_" ignores a field
    std::vector<std::unique_ptr<Stmt>> body;

    // Filled in by the checker.
    int tag = 0;
    std::vector<std::pair<std::string, const Type*>> fields;  // of the variant
};

struct Stmt {
    StmtKind kind;
    Loc loc;
    std::string name;  // Constant and For
    std::string op;    // Assign: "=", "+=", ...
    ExprPtr target, value, end;
    TypeExprPtr annotation;
    std::vector<std::unique_ptr<Stmt>> body, orelse;
    std::vector<Arm> arms;

    // Filled in by the checker.
    bool declares = false;
    bool is_static = false;  // top-level variable with a constant initializer
    const Type* type = nullptr;
    std::string cname;
};

using StmtPtr = std::unique_ptr<Stmt>;
using Block = std::vector<StmtPtr>;

struct Param {
    Loc loc;
    std::string name;
    TypeExprPtr annotation;  // null for self
    bool inout = false;
    bool take = false;   // the function becomes the owner
    bool infer = false;  // implicit self: the checker decides inout
    const Type* type = nullptr;
};

struct Function {
    Loc loc;
    std::string name;
    std::vector<std::string> type_params;  // not empty: a generic template
    Bounds bounds;
    std::vector<Param> params;  // a method's self is params[0]
    TypeExprPtr result_annotation;
    Block body;
    bool is_method = false;
    const Type* result = nullptr;
    std::string cname;
};

struct StructDecl {
    Loc loc;
    std::string name;
    std::vector<std::string> type_params;
    Bounds bounds;
    std::vector<Param> fields;
    std::vector<Function> methods;
};

struct Variant {
    Loc loc;
    std::string name;
    std::vector<Param> fields;
};

struct EnumDecl {
    Loc loc;
    std::string name;
    std::vector<std::string> type_params;
    Bounds bounds;
    std::vector<Variant> variants;
};

struct TraitDecl {
    Loc loc;
    std::string name;
    std::vector<Function> methods;  // signatures only, self not included
};

struct ExternFunction {
    Function function;  // signature only
    std::string header;  // empty for extern "C"
};

struct Import {
    Loc loc;
    std::vector<std::string> path;  // a.b.c
    int module = 0;                 // filled in by the loader
};

struct Module {
    std::string name;  // empty for the main file
    std::vector<Import> imports;
    std::vector<StructDecl> structs;
    std::vector<EnumDecl> enums;
    std::vector<ExternFunction> externs;
    std::vector<TraitDecl> traits;
    std::vector<Function> functions;
    Block top;  // top-level statements in source order
};

}  // namespace dust
