// Keeps safe code free of data races. A thread gets its own values (no inout, no
// pointers, nothing merely borrowed) and neither it nor anything it calls may
// touch a global variable that can change.
#include <map>
#include <set>

#include "mir_passes.hpp"

namespace dust::mir {
namespace {

bool holds_pointer(const Type* t) {
    if (t->kind == TypeKind::Pointer) return true;
    if (t->elem && holds_pointer(t->elem)) return true;
    for (const auto& field : t->fields)
        if (holds_pointer(field.second)) return true;
    for (const auto& variant : t->variants)
        for (const auto& field : variant.second)
            if (holds_pointer(field.second)) return true;
    return false;
}

// The first changeable global the function names, or an empty string.
std::string global_of(const Function& f, const std::set<std::string>& changeable) {
    std::string found;
    auto place = [&](const Place& p) {
        if (found.empty() && p.local < 0 && changeable.count(p.global)) found = p.global;
    };
    auto operand = [&](const Operand& o) {
        if (o.kind != Operand::Const) place(o.place);
    };
    for (const Block& b : f.blocks) {
        for (const Instruction& i : b.code) {
            if (i.kind == Instruction::Assign || i.kind == Instruction::Drop || i.has_dest)
                place(i.dest);
            for (const Operand& o : i.value.args) operand(o);
            for (const Operand& o : i.args) operand(o);
        }
        if (b.end.has_value) operand(b.end.value);
    }
    return found;
}

}  // namespace

void check_threads(const dust::Program& program, const Program& code) {
    std::map<std::string, std::string> names;  // symbol -> name in the source
    std::set<std::string> changeable;
    for (const Module& m : program.modules)
        for (const auto& s : m.top)
            if (s->is_static && s->kind != StmtKind::Constant) {
                changeable.insert(s->cname);
                names[s->cname] = s->name;
            }
    std::map<std::string, const Function*> functions;
    for (const Function& f : code.functions) functions[f.name] = &f;

    // A call through a function value may reach any function used as a value.
    std::set<std::string> as_values;
    auto note = [&](const Operand& o) {
        if (o.kind == Operand::Const && o.type->kind == TypeKind::Function) as_values.insert(o.text);
    };
    for (const Function& f : code.functions)
        for (const Block& b : f.blocks) {
            for (const Instruction& i : b.code) {
                for (const Operand& o : i.value.args) note(o);
                for (const Operand& o : i.args) note(o);
            }
            if (b.end.has_value) note(b.end.value);
            for (const Instruction& i : b.code)
                if (i.kind == Instruction::Assign && i.value.kind == Rvalue::Closure)
                    as_values.insert(i.value.op);
        }

    for (const Function& from : code.functions)
        for (const Block& b : from.blocks)
            for (const Instruction& start : b.code) {
                if (start.kind != Instruction::Spawn) continue;
                const Function& target = *functions.at(start.callee);
                for (int i = 0; i < target.params; ++i) {
                    const Local& p = target.locals[static_cast<std::size_t>(i)];
                    const std::string what =
                        "parameter '" + p.name + "' of '" + target.source + "'";
                    if (p.by_reference)
                        fail(start.loc, "a thread cannot share a variable: " + what + " is 'inout'");
                    if (holds_pointer(p.type))
                        fail(start.loc, "a pointer cannot be given to a thread: " + what);
                    if (p.borrowed && !p.type->copies)
                        fail(start.loc, what + " must be 'take': a thread owns what it is given");
                }
                if (holds_pointer(target.result))
                    fail(start.loc, "a thread cannot return a pointer");

                std::set<std::string> seen{target.name};
                std::vector<const Function*> work{&target};
                while (!work.empty()) {
                    const Function& f = *work.back();
                    work.pop_back();
                    if (const std::string global = global_of(f, changeable); !global.empty())
                        fail(start.loc, "'" + target.source + "' runs in a thread, but '" +
                                            f.source + "' uses the global variable '" +
                                            names[global] + "': pass it as a parameter");
                    auto visit = [&](const std::string& name) {
                        if (seen.insert(name).second) work.push_back(functions.at(name));
                    };
                    for (const Block& inner : f.blocks)
                        for (const Instruction& i : inner.code) {
                            if (i.kind == Instruction::Call && i.callee.empty())
                                for (const std::string& name : as_values) visit(name);
                            else if ((i.kind == Instruction::Call && !i.external) ||
                                     i.kind == Instruction::Spawn)
                                visit(i.callee);
                        }
                }
            }
}

}  // namespace dust::mir
