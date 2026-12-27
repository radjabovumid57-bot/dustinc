#include "mir_passes.hpp"

namespace dust::mir {
namespace {

std::string local(int i) { return "_" + std::to_string(i); }

std::string place(const Place& p) {
    std::string text = p.local < 0 ? p.global : p.deref ? "*" + local(p.local) : local(p.local);
    for (const Projection& step : p.path) {
        if (step.kind == Projection::Field) text += "." + step.field;
        else if (step.kind == Projection::Index) text += "[" + local(step.local) + "]";
        else text += "#" + std::to_string(step.tag) + "." + step.field;
    }
    return text;
}

std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '\n') out += "\\n";
        else if (c == '"' || c == '\\') out += std::string("\\") + c;
        else out += c;
    }
    return out + "\"";
}

std::string operand(const Operand& o) {
    if (o.kind == Operand::Copy) return place(o.place);
    if (o.kind == Operand::Ref) return "&" + place(o.place);
    if (o.kind == Operand::Move) return "move " + place(o.place);
    const std::string sign = o.negative ? "-" : "";
    if (o.type->kind == TypeKind::Str) return quoted(o.text);
    if (o.type->kind == TypeKind::Function) return o.text;
    if (o.type->kind == TypeKind::Bool) return o.number ? "true" : "false";
    if (o.type->kind == TypeKind::Float && !o.text.empty()) return sign + o.text;
    return sign + std::to_string(o.number);
}

std::string list(const std::vector<Operand>& items, const std::vector<std::string>& names = {}) {
    std::string text;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) text += ", ";
        if (i < names.size() && !names[i].empty()) text += names[i] + " = ";
        text += operand(items[i]);
    }
    return text;
}

std::string rvalue(const Rvalue& r, const Type* type) {
    switch (r.kind) {
        case Rvalue::Use: return operand(r.args[0]);
        case Rvalue::Unary: return r.op + " " + operand(r.args[0]);
        case Rvalue::Binary:
            return operand(r.args[0]) + " " + r.op + " " + operand(r.args[1]);
        case Rvalue::Convert: return type->name + "(" + operand(r.args[0]) + ")";
        case Rvalue::Struct: return type->name + "(" + list(r.args, r.names) + ")";
        case Rvalue::Variant:
            return type->name + "#" + std::to_string(r.tag) + "(" + list(r.args, r.names) + ")";
        case Rvalue::Array: return "[" + list(r.args) + "]";
        case Rvalue::Repeat:
            return "[" + operand(r.args[0]) + "; " + std::to_string(type->length) + "]";
        case Rvalue::Tag: return "tag " + operand(r.args[0]);
        case Rvalue::List: return "list[" + list(r.args) + "]";
        case Rvalue::Len: return "len " + operand(r.args[0]);
        case Rvalue::Pop: return "pop " + operand(r.args[0]);
        case Rvalue::Clone: return "clone " + operand(r.args[0]);
        case Rvalue::Builtin: return r.op + "(" + list(r.args) + ")";
        case Rvalue::Concat: return "concat " + list(r.args);
        case Rvalue::Text: return "str " + operand(r.args[0]);
        case Rvalue::AddressOf: return "address_of " + operand(r.args[0]);
        case Rvalue::Pointer: return r.op + "(" + list(r.args) + ")";
        case Rvalue::Channel: return "channel";
        case Rvalue::Closure: return "closure " + r.op + "(" + list(r.args, r.names) + ")";
        case Rvalue::Receive: return "receive " + list(r.args);
    }
    return "?";
}

std::string instruction(const Instruction& i) {
    switch (i.kind) {
        case Instruction::Assign:
            return place(i.dest) + " = " + rvalue(i.value, i.dest.type());
        case Instruction::Call:
            return (i.has_dest ? place(i.dest) + " = " : "") + "call " +
                   (i.callee.empty() ? operand(i.value.args[0]) : i.callee) + "(" +
                   list(i.args) + ")";
        case Instruction::Print:
            return "print(" + list(i.args) + ")";
        case Instruction::Drop:
            return "drop " + place(i.dest);
        case Instruction::Store:
            return i.callee + "(" + list(i.args) + ")";
        case Instruction::Push:
            return "push(" + list(i.args) + ")";
        case Instruction::Spawn:
            return place(i.dest) + " = spawn " + i.callee + "(" + list(i.args) + ")";
        case Instruction::Join:
            return (i.has_dest ? place(i.dest) + " = " : "") + "join " + list(i.args);
        case Instruction::Asm:
            return "asm " + quoted(i.callee);
        case Instruction::Send:
            return "send(" + list(i.args) + ")";
        case Instruction::Close:
            return "close " + list(i.args);
        case Instruction::Check:
            break;
    }
    const std::string value = operand(i.args[0]);
    switch (i.check) {
        case Instruction::Bounds: return "check " + value + " < " + std::to_string(i.limit);
        case Instruction::DivideByZero: return "check " + value + " != 0";
        case Instruction::Shift: return "check shift " + value;
        case Instruction::FloatRange: return "check " + value + " fits " + i.target->name;
    }
    return "?";
}

std::string block(int i) { return "bb" + std::to_string(i); }

std::string terminator(const Terminator& t) {
    switch (t.kind) {
        case Terminator::Goto: return "goto " + block(t.then);
        case Terminator::Branch:
            return "if " + operand(t.value) + " goto " + block(t.then) + " else " +
                   block(t.otherwise);
        case Terminator::Return: return t.has_value ? "return " + operand(t.value) : "return";
        case Terminator::Unreachable: return "unreachable";
        case Terminator::None: break;
    }
    return "<no terminator>";
}

}  // namespace

std::string print(const Program& program) {
    std::string out;
    for (const Function& f : program.functions) {
        out += "function " + f.name + "(";
        for (int i = 0; i < f.params; ++i) {
            const Local& p = f.locals[static_cast<std::size_t>(i)];
            out += (i ? ", " : "") + local(i) + ": " + (p.by_reference ? "inout " : "") +
                   p.type->name;
        }
        out += ")";
        if (f.result->kind != TypeKind::Void) out += " -> " + f.result->name;
        out += ":\n";
        for (std::size_t i = static_cast<std::size_t>(f.params); i < f.locals.size(); ++i) {
            const Local& l = f.locals[i];
            out += "    " + local(static_cast<int>(i)) + ": " + l.type->name +
                   (l.name.empty() ? "" : "  # " + l.name) + "\n";
        }
        for (std::size_t i = 0; i < f.blocks.size(); ++i) {
            out += "  " + block(static_cast<int>(i)) + ":\n";
            for (const Instruction& step : f.blocks[i].code)
                out += "    " + instruction(step) + "\n";
            out += "    " + terminator(f.blocks[i].end) + "\n";
        }
        out += "\n";
    }
    return out;
}

}  // namespace dust::mir
