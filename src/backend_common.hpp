#pragma once
// Shared by the LLVM and Cranelift backends: the memory layout of types and the
// C helpers their code calls. Values cross into C only by pointer.
#include <map>
#include <string>
#include <vector>

#include <set>

#include "mir.hpp"

namespace dust {

struct Layout {
    std::uint64_t size = 0, align = 1;
};

inline std::uint64_t round_up(std::uint64_t n, std::uint64_t align) {
    return (n + align - 1) / align * align;
}

// Natural alignment, as on every 64-bit target. The C side asserts these sizes.
inline Layout record_layout(const Fields& fields);

inline Layout layout(const Type* t) {
    switch (t->kind) {
        case TypeKind::Bool: return {1, 1};
        case TypeKind::Int:
        case TypeKind::Float: {
            const auto bytes = static_cast<std::uint64_t>(t->bits / 8);
            return {bytes, bytes};
        }
        case TypeKind::Pointer:
        case TypeKind::Task:
        case TypeKind::Channel: return {8, 8};
        case TypeKind::Function: return {16, 8};
        case TypeKind::Str:
        case TypeKind::List: return {24, 8};
        case TypeKind::Array: {
            const Layout e = layout(t->elem);
            return {e.size * t->length, e.align};
        }
        case TypeKind::Struct: return record_layout(t->fields);
        case TypeKind::Enum: break;
        case TypeKind::Void: return {0, 1};
    }
    Layout u;
    for (const auto& variant : t->variants) {
        const Layout v = record_layout(variant.second);
        if (v.size > u.size) u.size = v.size;
        if (v.align > u.align) u.align = v.align;
    }
    const std::uint64_t align = u.align > 4 ? u.align : 4;
    return {round_up(round_up(4, u.align) + round_up(u.size, u.align), align), align};
}

inline Layout record_layout(const Fields& fields) {
    Layout r;
    for (const auto& field : fields) {
        const Layout f = layout(field.second);
        r.size = round_up(r.size, f.align) + f.size;
        if (f.align > r.align) r.align = f.align;
    }
    r.size = round_up(r.size, r.align);
    return r;
}

inline bool in_memory(const Type* t) { return t->kind == TypeKind::Str || t->is_aggregate(); }

inline std::size_t field_index(const Fields& fields, const std::string& name) {
    std::size_t i = 0;
    while (i < fields.size() && fields[i].first != name) ++i;
    return i;
}

// The C helpers. Each function registers the definition and returns the name.
class Helpers {
public:
    std::map<std::string, std::string> all;  // name -> definition

    std::string add(const std::string& name, const std::string& text) {
        all[name] = text;
        return name;
    }
    std::string panic() {
        return add("dustw_panic",
                   "void dustw_panic(const char* file, int line, const char* message) {\n"
                   "    dust_panic(file, line, message);\n}");
    }
    std::string put() { return add("dustw_putchar", "void dustw_putchar(int c) { putchar(c); }"); }
    std::string concat() {
        return add("dustw_concat",
                   "void dustw_concat(dust_str* out, const dust_str* a, const dust_str* b) {\n"
                   "    *out = dust_new_str(a->data, a->len, b->data, b->len);\n}");
    }
    std::string compare() {
        return add("dustw_strcmp", "int dustw_strcmp(const dust_str* a, const dust_str* b) {\n"
                                   "    return dust_strcmp(a->data, b->data);\n}");
    }
    std::string call_value(const Type* fn) {
        const std::string name = "dustw_call_" + fn->cname;
        const bool returns = fn->elem->kind != TypeKind::Void;
        std::string params, types, args;
        auto join = [](std::string& list, const std::string& item) {
            list += (list.empty() ? "" : ", ") + item;
        };
        if (returns) {
            join(params, fn->elem->cname + "* out");
            join(types, fn->elem->cname + "*");
            join(args, "out");
        }
        join(params, "const " + fn->cname + "* f");
        for (std::size_t i = 0; i < fn->params.size(); ++i) {
            const std::string a = "a" + std::to_string(i);
            join(params, fn->params[i]->cname + "* " + a);
            join(types, fn->params[i]->cname + "*");
            join(args, a);
        }
        return add(name, "void " + name + "(" + params + ") {\n    if (f->env) ((void (*)(void*" +
                             (types.empty() ? "" : ", ") + types + "))f->code)(f->env" +
                             (args.empty() ? "" : ", ") + args + ");\n    else ((void (*)(" +
                             (types.empty() ? "void" : types) + "))f->code)(" + args + ");\n}");
    }
    std::string compare_values(const Type* fn) {
        const std::string name = "dustw_cmp_" + fn->cname;
        return add(name, "int " + name + "(const " + fn->cname + "* a, const " + fn->cname +
                             "* b) { return dust_cmp_" + fn->cname + "(a, b); }");
    }
    std::string join(const Type* task) {
        const std::string name = "dustw_join_" + task->cname;
        const Type* result = task->elem;
        const bool returns = result->kind != TypeKind::Void;
        return add(name, "void " + name + "(" + (returns ? result->cname + "* out, " : "") +
                             task->cname + "* t) { dust_join_" + task->cname + "(t" +
                             (returns ? ", out" : "") + "); }");
    }
    std::string channel_new(const Type* c) {
        const std::string name = "dustw_new_" + c->cname;
        return add(name, "void " + name + "(" + c->cname + "* out) { *out = dust_new_" + c->cname +
                             "(); }");
    }
    std::string send(const Type* c) {
        const std::string name = "dustw_send_" + c->cname;
        return add(name, "void " + name + "(" + c->cname + "* c, const " + c->elem->cname +
                             "* v, const char* file, int line) { dust_send_" + c->cname +
                             "(c, *v, file, line); }");
    }
    std::string receive(const Type* c) {
        const std::string name = "dustw_receive_" + c->cname;
        return add(name, "void " + name + "(bool* out, " + c->cname + "* c, " + c->elem->cname +
                             "* v) { *out = dust_receive_" + c->cname + "(c, v); }");
    }
    std::string channel_close(const Type* c) {
        const std::string name = "dustw_close_" + c->cname;
        return add(name, "void " + name + "(" + c->cname + "* c) { dust_close_" + c->cname +
                             "(c); }");
    }
    std::string at(const Type* list) {
        const std::string name = "dustw_at_" + list->cname;
        return add(name, "void* " + name + "(const " + list->cname +
                             "* l, uint64_t i, const char* file, int line) {\n"
                             "    return dust_at_" + list->cname + "(l, i, file, line);\n}");
    }
    std::string drop(const Type* t) {
        const std::string name = "dustw_drop_" + t->cname;
        return add(name, "void " + name + "(" + t->cname + "* v) { dust_drop_" + t->cname + "(v); }");
    }
    std::string clone(const Type* t) {
        const std::string name = "dustw_clone_" + t->cname;
        return add(name, "void " + name + "(" + t->cname + "* out, const " + t->cname +
                             "* v) { *out = dust_clone_" + t->cname + "(v); }");
    }
    std::string push(const Type* list) {
        const std::string name = "dustw_push_" + list->cname;
        return add(name, "void " + name + "(" + list->cname + "* l, const " + list->elem->cname +
                             "* v) { dust_push_" + list->cname + "(l, *v); }");
    }
    std::string pop(const Type* list) {
        const std::string name = "dustw_pop_" + list->cname;
        return add(name, "void " + name + "(" + list->elem->cname + "* out, " + list->cname +
                             "* l, const char* file, int line) {\n"
                             "    *out = dust_pop_" + list->cname + "(l, file, line);\n}");
    }
    std::string print(const Type* t) {
        const std::string name = "dustw_print_" + t->cname;
        std::string body;
        if (t->kind == TypeKind::Bool) body = "fputs(*v ? \"true\" : \"false\", stdout);";
        else if (t->kind == TypeKind::Str) body = "fwrite(v->data, 1, (size_t)v->len, stdout);";
        else if (t->kind == TypeKind::Float) body = "dust_print_float(*v);";
        else if (t->is_signed) body = "printf(\"%lld\", (long long)*v);";
        else body = "printf(\"%llu\", (unsigned long long)*v);";
        return add(name, "void " + name + "(const " + t->cname + "* v) { " + body + " }");
    }

    // A helper that hands every argument to the C function `target`. A reference
    // is passed on as the pointer it is; anything else by value. The helper takes
    // (out if result), one pointer per argument, then (file, line if located).
    std::string forward(const std::string& name, const std::string& target,
                        const std::vector<mir::Operand>& args, const Type* result, bool located,
                        bool external) {
        std::string params, passed;
        auto join = [](std::string& list, const std::string& item) {
            list += (list.empty() ? "" : ", ") + item;
        };
        if (result) join(params, result->cname + "* out");
        for (std::size_t i = 0; i < args.size(); ++i) {
            const mir::Operand& o = args[i];
            const std::string a = "a" + std::to_string(i);
            const bool reference = o.kind == mir::Operand::Ref;
            join(params, (reference ? "" : "const ") + o.type->cname + "* " + a);
            if (external && o.type->kind == TypeKind::Str) join(passed, a + "->data");
            else if (external && o.type->kind == TypeKind::Function)
                join(passed, "dust_plain_" + o.type->cname + "(*" + a + ")");
            else join(passed, reference ? a : "*" + a);
        }
        if (located) {
            join(params, "const char* file, int line");
            join(passed, "file, line");
        }
        return add(name, "void " + name + "(" + (params.empty() ? "void" : params) + ") {\n    " +
                             (result ? "*out = " : "") + target + "(" + passed + ");\n}");
    }

    // The name of the helper for a runtime function such as "find".
    static std::string builtin_name(const mir::Rvalue& r) {
        std::string name = "dustw_b_" + r.op;
        for (const auto& a : r.args)
            name += "_" + std::to_string(a.type->bits) + (a.type->is_signed ? "s" : "u");
        return name;
    }
    static std::string text_function(const Type* from) {
        return std::string("dust_str_") + (from->kind == TypeKind::Bool    ? "bool"
                                           : from->kind == TypeKind::Float ? "float"
                                           : from->is_signed               ? "int"
                                                                           : "uint");
    }
};

// The functions some thread starts in: C has to be able to call them.
inline std::set<std::string> spawned_functions(const mir::Program& code) {
    std::set<std::string> found;
    for (const auto& f : code.functions)
        for (const auto& block : f.blocks)
            for (const auto& i : block.code)
            {
                if (i.kind == mir::Instruction::Spawn) found.insert(i.callee);
                if (i.kind == mir::Instruction::Assign && i.value.kind == mir::Rvalue::Closure)
                    found.insert(i.value.op);
            }
    return found;
}

// What follows the helpers in the C file: layout checks, then main.
inline std::string support_tail(const std::vector<const Type*>& aggregates,
                                const Helpers& helpers) {
    std::string out;
    for (const Type* t : aggregates)
        out += "typedef char dustw_size_" + t->cname + "[sizeof(" + t->cname +
               ") == " + std::to_string(layout(t).size) + " ? 1 : -1];\n";
    for (const auto& [name, text] : helpers.all) out += text + "\n";
    out +=
        "void dust_entry(void);\n"
        "int main(void) {\n"
        "#ifdef _WIN32\n"
        "    SetConsoleOutputCP(65001);\n"
        "#endif\n"
        "    dust_entry();\n"
        "    if (getenv(\"DUST_LEAK_CHECK\") && dust_live != 0) {\n"
        "        fprintf(stderr, \"leaked %ld blocks\\n\", dust_live);\n"
        "        return 102;\n"
        "    }\n"
        "    return 0;\n"
        "}\n";
    return out;
}

}  // namespace dust
