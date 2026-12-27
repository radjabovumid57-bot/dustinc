#pragma once
// DUSTINC MIR: each function is a control-flow graph of basic blocks over typed
// locals. Backends and analyses work on this form and never look at the AST.
#include <cstdint>
#include <string>
#include <vector>

#include "diagnostic.hpp"
#include "types.hpp"

namespace dust::mir {

struct Projection {
    enum Kind { Field, Index, Payload };
    Kind kind = Field;
    std::string field;               // Field and Payload
    int local = -1;                  // Index: the local that holds the index
    int tag = 0;                     // Payload: the enum variant
    const Type* type = nullptr;      // type after this step
    bool list = false;               // Index into a List: checked at each access
    Loc loc;
};

// A variable or a part of it.
struct Place {
    int local = -1;            // -1: a global
    std::string global;        // name of the global
    bool deref = false;        // the local is an inout parameter
    const Type* base = nullptr;  // type of the variable itself
    std::vector<Projection> path;

    const Type* type() const { return path.empty() ? base : path.back().type; }
};

struct Operand {
    // Move: the source gives up what it owns. Ref: the address of a place, for inout.
    enum Kind { Const, Copy, Ref, Move };
    Kind kind = Const;
    Place place;                     // Copy and Ref
    const Type* type = nullptr;
    std::uint64_t number = 0;        // Const: Int and Bool
    bool negative = false;           // Const: Int and Float
    std::string text;                // Const: Float spelling or string
};

struct Rvalue {
    enum Kind {
        Use,      // args[0]
        Unary,    // op args[0]
        Binary,   // args[0] op args[1]; integers wrap
        Convert,  // args[0] to the destination type
        Struct,   // names[i] = args[i]
        Variant,  // tag, names[i] = args[i]
        Array,    // args
        Repeat,   // args[0], repeated
        Tag,      // variant number of args[0]
        List,     // a new list of args
        Len,      // length of the list args[0]
        Pop,      // removes and returns the last element of &args[0]
        Clone,    // a deep copy of args[0]
        AddressOf,  // the address of the place in args[0]
        Pointer,    // op on args[0]: load, offset, atomic_add, compare_exchange, ...
        Concat,     // a new string: args[0] then args[1]
        Text,       // args[0] written as a new string
        Builtin,    // the runtime function dust_<op>(args)
        Channel,    // a new channel
        Closure,    // the function `op` together with the values args
        Receive,    // takes the next value of channel args[0] into &args[1]; false when closed
    };
    Kind kind = Use;
    std::string op;
    std::vector<Operand> args;
    std::vector<std::string> names;
    int tag = 0;
};

struct Instruction {
    enum Kind {
        Assign,  // dest = value
        Call,    // [dest =] callee(args)
        Print,   // print(args)
        Check,   // stop the program unless it holds
        Drop,    // free what dest owns and leave it empty
        Push,    // append args[1] to the list &args[0]
        Store,   // write args[1] through the pointer args[0]; callee says how
        Spawn,   // dest = a new thread running callee(args)
        Join,    // [dest =] what the thread args[0] returned
        Send,    // put args[1] into the channel args[0]
        Close,   // close the channel args[0]
        Asm,     // the machine instructions in callee
    };
    enum CheckKind { Bounds, DivideByZero, Shift, FloatRange };
    Kind kind = Assign;
    Place dest;
    bool has_dest = false;  // Call
    Rvalue value;           // Assign
    std::string callee;     // Call: empty for a function value, held in value.args[0]
    bool external = false;  // Call: a C function
    std::vector<Operand> args;  // Call, Print, Check
    CheckKind check = Bounds;
    std::uint64_t limit = 0;       // Bounds: the length
    const Type* target = nullptr;  // FloatRange: the integer type
    Loc loc;
};

struct Terminator {
    enum Kind { None, Goto, Branch, Return, Unreachable };
    Kind kind = None;
    Loc loc;
    Operand value;  // Branch condition or returned value
    bool has_value = false;
    int then = -1, otherwise = -1;  // Goto uses then
};

struct Block {
    std::vector<Instruction> code;
    Terminator end;
};

struct Local {
    const Type* type = nullptr;
    std::string name;          // source name; empty for a temporary
    bool by_reference = false;  // inout parameter
    bool borrowed = false;      // only looks at a value someone else owns
    bool walked = false;        // the view a 'for' loop has of its list
    bool element = false;       // the variable of such a loop
};

struct Function {
    std::string name;    // symbol
    std::string source;  // name in messages and dumps
    const Type* result = nullptr;
    int params = 0;  // the first locals
    std::vector<Local> locals;
    std::vector<Block> blocks;  // blocks[0] is the entry
};

struct Program {
    std::vector<Function> functions;
    int entry = -1;  // the function holding the top-level code
};

}  // namespace dust::mir
