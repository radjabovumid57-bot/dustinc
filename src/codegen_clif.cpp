// Translates MIR to the text form of Cranelift IR. As in the LLVM backend, every
// operand is handled as the address of its value. Anything Cranelift does not
// express (volatile, atomics, the runtime) is a call of a C helper.
#include "codegen_clif.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>

#include "backend_common.hpp"
#include "codegen_c.hpp"

namespace dust {
namespace {

// Addresses are i64 and bool is i8.
std::string clif_type(const Type* t) {
    switch (t->kind) {
        case TypeKind::Bool: return "i8";
        case TypeKind::Int: return "i" + std::to_string(t->bits);
        case TypeKind::Float: return t->bits == 32 ? "f32" : "f64";
        default: return "i64";
    }
}

class Emitter {
public:
    Emitter(const Program& program, const mir::Program& code, const std::vector<std::string>& files,
            bool windows)
        : prog_(program), code_(code), files_(files),
          convention_(windows ? "windows_fastcall" : "system_v") {}

    ClifOutput run() {
        ClifOutput out;
        for (const auto& f : code_.functions) {
            function(f);
            out.clif += text_ + "\n";
        }
        out.support = emit_c_prelude(prog_) + emit_c_globals(prog_) + constants_ +
                      support_tail(prog_.aggregates, helpers_);
        return out;
    }

private:
    const Program& prog_;
    const mir::Program& code_;
    const std::vector<std::string>& files_;
    const std::string convention_;
    Helpers helpers_;
    std::string constants_;                       // C definitions
    std::map<std::string, std::string> texts_;    // bytes -> symbol of the characters
    std::map<std::string, std::string> strings_;  // bytes -> symbol of a dust_str

    // The function being written.
    const mir::Function* f_ = nullptr;
    std::string text_, slots_, references_, entry_, body_;
    std::map<std::string, std::string> symbols_;  // symbol -> global value
    std::map<std::string, std::string> callees_;  // "name(params) -> result" -> fnN
    int values_ = 0, slot_count_ = 0, block_count_ = 0;

    // ---- constants ----

    std::string text(const std::string& bytes) {
        std::string& name = texts_[bytes];
        if (name.empty()) {
            name = "dustk_text" + std::to_string(texts_.size());
            constants_ += "const char " + name + "[] = " + c_string(bytes) + ";\n";
        }
        return name;
    }

    std::string string_constant(const std::string& bytes) {
        std::string& name = strings_[bytes];
        if (name.empty()) {
            name = "dustk_str" + std::to_string(strings_.size());
            constants_ += "const dust_str " + name + " = {" + c_string(bytes) + ", " +
                          std::to_string(bytes.size()) + "u, false};\n";
        }
        return name;
    }

    // ---- instructions ----

    std::string next() { return "v" + std::to_string(++values_); }
    void line(const std::string& s) { body_ += "    " + s + "\n"; }
    std::string let(const std::string& s) {
        const std::string v = next();
        line(v + " = " + s);
        return v;
    }
    std::string new_block() { return "block" + std::to_string(++block_count_); }
    void start(const std::string& block) { body_ += block + ":\n"; }

    std::string slot(std::uint64_t size, std::uint64_t align) {
        const std::string name = "ss" + std::to_string(slot_count_++);
        slots_ += "    " + name + " = explicit_slot " + std::to_string(size) + ", align = " +
                  std::to_string(align) + "\n";
        return name;
    }

    std::string iconst(const std::string& type, std::uint64_t value) {
        return let("iconst." + type + " " + std::to_string(static_cast<long long>(value)));
    }

    std::string symbol(const std::string& name) {
        std::string& global = symbols_[name];
        if (global.empty()) {
            global = "gv" + std::to_string(symbols_.size() - 1);
            references_ += "    " + global + " = symbol colocated %" + name + "\n";
        }
        return let("symbol_value.i64 " + global);
    }

    std::string offset(const std::string& base, std::uint64_t bytes) {
        return bytes ? let("iadd " + base + ", " + iconst("i64", bytes)) : base;
    }

    // Calls `name`; `types` are the parameter types and `result` may be empty.
    std::string call(const std::string& name, const std::string& types,
                     const std::string& arguments, const std::string& result = "") {
        const std::string signature =
            "(" + types + ")" + (result.empty() ? "" : " -> " + result) + " " + convention_;
        std::string& fn = callees_[name + signature];
        if (fn.empty()) {
            const std::string n = std::to_string(callees_.size() - 1);
            fn = "fn" + n;
            references_ += "    sig" + n + " = " + signature + "\n";
            references_ += "    fn" + n + " = colocated %" + name + " sig" + n + "\n";
        }
        const std::string invocation = "call " + fn + "(" + arguments + ")";
        if (result.empty()) {
            line(invocation);
            return "";
        }
        return let(invocation);
    }

    // A call of a helper whose parameters are all addresses.
    void call_addresses(const std::string& name, const std::vector<std::string>& arguments) {
        std::string types, values;
        for (const auto& a : arguments) {
            types += (types.empty() ? "i64" : ", i64");
            values += (values.empty() ? "" : ", ") + a;
        }
        call(name, types, values);
    }

    std::string load(const Type* t, const std::string& from) {
        return let("load." + clif_type(t) + " " + from);
    }
    void store_value(const std::string& value, const std::string& to) {
        line("store " + value + ", " + to);
    }

    void copy_bytes(const std::string& to, const std::string& from, std::uint64_t size) {
        const std::string n = iconst("i64", size);
        call("memcpy", "i64, i64, i64", to + ", " + from + ", " + n, "i64");
    }
    void clear(const std::string& to, std::uint64_t size) {
        const std::string zero = iconst("i32", 0);
        const std::string n = iconst("i64", size);
        call("memset", "i64, i32, i64", to + ", " + zero + ", " + n, "i64");
    }
    void copy(const Type* t, const std::string& to, const std::string& from) {
        if (in_memory(t)) copy_bytes(to, from, layout(t).size);
        else store_value(load(t, from), to);
    }

    // An integer (or bool) value widened or narrowed to `bits`.
    std::string resize(const std::string& value, const Type* from, int bits) {
        const int have = from->kind == TypeKind::Bool ? 8 : from->bits;
        if (have == bits) return value;
        const std::string op = have > bits ? "ireduce" : from->is_signed ? "sextend" : "uextend";
        return let(op + ".i" + std::to_string(bits) + " " + value);
    }

    std::string float_constant(int bits, double value) {
        if (bits == 32) {
            const float narrow = static_cast<float>(value);
            std::uint32_t raw = 0;
            std::memcpy(&raw, &narrow, sizeof raw);
            return let("bitcast.f32 " + let("iconst.i32 " + std::to_string(
                                                static_cast<std::int32_t>(raw))));
        }
        std::uint64_t raw = 0;
        std::memcpy(&raw, &value, sizeof raw);
        return let("bitcast.f64 " + iconst("i64", raw));
    }

    // The arguments that say where in the source a helper was called from.
    std::pair<std::string, std::string> where(Loc loc) {
        const std::string file = symbol(text(files_[static_cast<std::size_t>(loc.file)]));
        const std::string number = iconst("i32", static_cast<std::uint64_t>(loc.line));
        return {file, number};
    }

    void panic(const std::string& file, const std::string& number, const char* message) {
        const std::string what = symbol(text(message));
        call(helpers_.panic(), "i64, i32, i64", file + ", " + number + ", " + what);
        line("trap user1");
    }

    void panic_if(const std::string& condition, Loc loc, const char* message) {
        const std::string fail = new_block(), ok = new_block();
        line("brif " + condition + ", " + fail + ", " + ok);
        start(fail);
        const auto at = where(loc);
        panic(at.first, at.second, message);
        start(ok);
    }

    // Signed a + b, a - b or a * b; the program stops if it does not fit.
    std::string checked(const Type* type, const std::string& a, const std::string& op,
                        const std::string& b) {
        const std::string t = clif_type(type);
        std::string result, bad;
        if (op == "*" && type->bits < 64) {
            const std::string wide = let("imul " + let("sextend.i64 " + a) + ", " +
                                         let("sextend.i64 " + b));
            result = let("ireduce." + t + " " + wide);
            bad = let("icmp ne " + let("sextend.i64 " + result) + ", " + wide);
        } else if (op == "*") {
            result = let("imul " + a + ", " + b);
            const std::string high = let("smulhi " + a + ", " + b);
            const std::string sign = let("sshr " + result + ", " + iconst("i64", 63));
            bad = let("icmp ne " + high + ", " + sign);
        } else {
            result = let(std::string(op == "+" ? "iadd " : "isub ") + a + ", " + b);
            const std::string one = let("bxor " + a + ", " + (op == "+" ? result : b));
            const std::string two = let("bxor " + (op == "+" ? b : a) + ", " + result);
            const std::string both = let("band " + one + ", " + two);
            bad = let("icmp slt " + both + ", " + iconst(t, 0));
        }
        panic_if(bad, at_, "integer overflow");
        return result;
    }

    // ---- places and operands ----

    std::string local(int n) {
        const std::string id = std::to_string(n);
        if (f_->locals[static_cast<std::size_t>(n)].by_reference) return "v" + param_value_[n];
        return let("stack_addr.i64 ss" + id);
    }
    std::map<int, std::string> param_value_;  // by_reference local -> value number

    std::string address(const mir::Place& p) {
        std::string at = p.local < 0 ? symbol(p.global) : local(p.local);
        const Type* type = p.base;
        for (const auto& step : p.path) {
            if (step.kind == mir::Projection::Field) {
                at = offset(at, field_offset(type->fields, step.field));
            } else if (step.kind == mir::Projection::Payload) {
                const Fields& fields = type->variants[static_cast<std::size_t>(step.tag)].second;
                at = offset(at, payload_offset(type) + field_offset(fields, step.field));
            } else {
                const Type* kind = f_->locals[static_cast<std::size_t>(step.local)].type;
                const std::string index = resize(load(kind, local(step.local)), kind, 64);
                if (step.list) {
                    const auto from = where(step.loc);
                    at = call(helpers_.at(type), "i64, i64, i64, i32",
                              at + ", " + index + ", " + from.first + ", " + from.second, "i64");
                } else {
                    at = element(at, type->elem, index);
                }
            }
            type = step.type;
        }
        return at;
    }

    std::string element(const std::string& base, const Type* elem, const std::string& index) {
        const std::string size = iconst("i64", layout(elem).size);
        return let("iadd " + base + ", " + let("imul " + index + ", " + size));
    }

    static std::uint64_t field_offset(const Fields& fields, const std::string& name) {
        std::uint64_t at = 0;
        for (const auto& field : fields) {
            const Layout f = layout(field.second);
            at = round_up(at, f.align);
            if (field.first == name) break;
            at += f.size;
        }
        return at;
    }

    // Where the union of an enum starts, after its 4-byte tag.
    static std::uint64_t payload_offset(const Type* t) {
        std::uint64_t align = 1;
        for (const auto& variant : t->variants) {
            const Layout v = record_layout(variant.second);
            if (v.align > align) align = v.align;
        }
        return round_up(4, align);
    }

    std::string operand(const mir::Operand& o) {
        if (o.kind != mir::Operand::Const) return address(o.place);
        if (o.type->kind == TypeKind::Str) return symbol(string_constant(o.text));
        const Layout l = layout(o.type);
        const std::string name = slot(l.size, l.align);
        if (o.type->kind == TypeKind::Function) {
            // A named function: the code and no captured values.
            const std::string at = let("stack_addr.i64 " + name);
            store_value(function_address(o.text), at);
            store_value(iconst("i64", 0), let("iadd " + at + ", " + iconst("i64", 8)));
            return at;
        }
        std::string value;
        if (o.type->kind == TypeKind::Float) {
            const double number = o.text.empty() ? static_cast<double>(o.number)
                                                 : std::strtod(o.text.c_str(), nullptr);
            value = float_constant(o.type->bits, o.negative ? -number : number);
        } else {
            std::uint64_t bits = o.negative ? 0 - o.number : o.number;
            if (o.type->kind == TypeKind::Bool) bits = bits != 0;
            const int width = o.type->kind == TypeKind::Bool ? 8 : o.type->bits;
            // Cranelift wants the immediate sign-extended from its width.
            if (width < 64) {
                bits &= (std::uint64_t{1} << width) - 1;
                if (bits >> (width - 1)) bits |= ~((std::uint64_t{1} << width) - 1);
            }
            value = iconst(clif_type(o.type), bits);
        }
        const std::string at = let("stack_addr.i64 " + name);
        store_value(value, at);
        return at;
    }

    std::string value(const mir::Operand& o) { return load(o.type, operand(o)); }

    // "(i64, i64) convention" for a function that takes `count` addresses.
    std::string signature_of(std::size_t count) const {
        std::string types;
        for (std::size_t n = 0; n < count; ++n) types += n ? ", i64" : "i64";
        return "(" + types + ") " + convention_;
    }

    std::string function_address(const std::string& name) {
        for (const auto& f : code_.functions) {
            if (f.name != name) continue;
            const std::size_t count = static_cast<std::size_t>(f.params) +
                                      (f.result->kind != TypeKind::Void ? 1 : 0);
            const std::string signature = signature_of(count);
            std::string& fn = callees_[name + signature];
            if (fn.empty()) {
                const std::string n = std::to_string(callees_.size() - 1);
                fn = "fn" + n;
                references_ += "    sig" + n + " = " + signature + "\n";
                references_ += "    fn" + n + " = colocated %" + name + " sig" + n + "\n";
            }
            return let("func_addr.i64 " + fn);
        }
        throw std::runtime_error("internal compiler error: no function " + name);
    }

    void call_c(const std::string& name, const std::string& target,
                const std::vector<mir::Operand>& args, const Type* result, const std::string& dest,
                const Loc* loc, bool external) {
        std::string types, values;
        auto add = [&](const std::string& type, const std::string& v) {
            types += (types.empty() ? "" : ", ") + type;
            values += (values.empty() ? "" : ", ") + v;
        };
        if (result) add("i64", dest);
        for (const auto& o : args) add("i64", operand(o));
        if (loc) {
            const auto from = where(*loc);
            add("i64", from.first);
            add("i32", from.second);
        }
        call(helpers_.forward(name, target, args, result, loc != nullptr, external), types, values);
    }

    // ---- functions ----

    void function(const mir::Function& f) {
        f_ = &f;
        slots_.clear();
        references_.clear();
        body_.clear();
        symbols_.clear();
        callees_.clear();
        param_value_.clear();
        values_ = 0;
        slot_count_ = static_cast<int>(f.locals.size());
        block_count_ = static_cast<int>(f.blocks.size());

        std::string types, params;
        std::vector<std::string> incoming;
        auto parameter = [&] {
            const std::string v = next();
            types += (types.empty() ? "i64" : ", i64");
            params += (params.empty() ? "" : ", ") + v + ": i64";
            return v;
        };
        std::string result;
        if (f.result->kind != TypeKind::Void) result = parameter();
        for (int i = 0; i < f.params; ++i) {
            incoming.push_back(parameter());
            if (f.locals[static_cast<std::size_t>(i)].by_reference)
                param_value_[i] = incoming.back().substr(1);
        }
        result_ = result;

        // Every local has the slot of its own number.
        for (std::size_t i = 0; i < f.locals.size(); ++i) {
            const Layout l = layout(f.locals[i].type);
            slots_ += "    ss" + std::to_string(i) + " = explicit_slot " +
                      std::to_string(l.size ? l.size : 1) + ", align = " +
                      std::to_string(l.align) + "\n";
        }
        for (std::size_t i = 0; i < f.locals.size(); ++i) {
            const mir::Local& l = f.locals[i];
            if (l.by_reference) continue;
            if (static_cast<int>(i) < f.params)
                copy(l.type, local(static_cast<int>(i)), incoming[i]);
            else if (l.type->owns && !l.borrowed)
                clear(local(static_cast<int>(i)), layout(l.type).size);
        }
        line("jump block1");
        for (std::size_t i = 0; i < f.blocks.size(); ++i) {
            start("block" + std::to_string(i + 1));
            for (const auto& step : f.blocks[i].code) instruction(step);
            terminator(f.blocks[i].end);
        }

        text_ = "function %" + f.name + "(" + types + ") " + convention_ + " {\n" + slots_ +
                references_ + "\nblock0(" + params + "):\n" + body_ + "}\n";
    }
    std::string result_;  // the address the result is written to

    void spawn(const mir::Instruction& i) {
        const std::string name = "dustw_spawn_" + i.callee;
        for (const auto& target : code_.functions)
            if (target.name == i.callee)
                helpers_.add(name, emit_c_spawn(target, i.dest.type(), true));
        std::vector<std::string> args{address(i.dest)};
        for (const auto& a : i.args) args.push_back(operand(a));
        call_addresses(name, args);
    }

    Loc at_{0, 0, 0};  // where the instruction being written comes from

    void instruction(const mir::Instruction& i) {
        at_ = i.loc;
        switch (i.kind) {
            case mir::Instruction::Assign:
                assign(i);
                break;
            case mir::Instruction::Call: {
                const std::string dest = i.has_dest ? address(i.dest) : "";
                if (i.external) {
                    call_c("dustw_x_" + i.callee, i.callee, i.args,
                           i.has_dest ? i.dest.type() : nullptr, dest, nullptr, true);
                    break;
                }
                std::vector<std::string> args;
                if (i.has_dest) args.push_back(dest);
                for (const auto& a : i.args) args.push_back(operand(a));
                if (!i.callee.empty()) {
                    call_addresses(i.callee, args);
                    break;
                }
                const std::string helper = helpers_.call_value(i.value.args[0].type);
                args.insert(args.begin() + (i.has_dest ? 1 : 0), operand(i.value.args[0]));
                call_addresses(helper, args);
                break;
            }
            case mir::Instruction::Print:
                for (std::size_t n = 0; n < i.args.size(); ++n) {
                    if (n) put(' ');
                    const std::string name = helpers_.print(i.args[n].type);
                    call_addresses(name, {operand(i.args[n])});
                }
                put('\n');
                break;
            case mir::Instruction::Check:
                check(i);
                break;
            case mir::Instruction::Spawn:
                spawn(i);
                break;
            case mir::Instruction::Join: {
                const Type* task = i.args[0].type;
                const std::string name = helpers_.join(task);
                const std::string dest = i.has_dest ? address(i.dest) : "";
                const std::string from = address(i.args[0].place);
                if (i.has_dest) call_addresses(name, {dest, from});
                else call_addresses(name, {from});
                break;
            }
            case mir::Instruction::Asm:
                fail(i.loc, "asm() is not available with the Cranelift backend");
            case mir::Instruction::Send: {
                const std::string name = helpers_.send(i.args[0].type);
                const std::string channel = operand(i.args[0]);
                const std::string item = operand(i.args[1]);
                const auto at = where(i.loc);
                call(name, "i64, i64, i64, i32",
                     channel + ", " + item + ", " + at.first + ", " + at.second);
                break;
            }
            case mir::Instruction::Close: {
                const std::string name = helpers_.channel_close(i.args[0].type);
                call_addresses(name, {operand(i.args[0])});
                break;
            }
            case mir::Instruction::Drop: {
                const std::string name = helpers_.drop(i.dest.type());
                call_addresses(name, {address(i.dest)});
                break;
            }
            case mir::Instruction::Store:
                store(i);
                break;
            case mir::Instruction::Push: {
                const std::string name = helpers_.push(i.args[0].type);
                const std::string list = operand(i.args[0]);
                call_addresses(name, {list, operand(i.args[1])});
                break;
            }
        }
        // What was moved away is left empty, so freeing it again does nothing.
        for (const auto* operands : {&i.value.args, &i.args})
            for (const mir::Operand& o : *operands)
                if (o.kind == mir::Operand::Move) clear(address(o.place), layout(o.type).size);
    }

    void put(char c) {
        const std::string v = iconst("i32", static_cast<std::uint64_t>(c));
        call(helpers_.put(), "i32", v);
    }

    // A helper around one C statement on pointer `p`; the other parameters are
    // addresses too.
    std::string memory_helper(const std::string& op, const Type* elem, const std::string& params,
                              const std::string& statement) {
        const std::string name = "dustw_" + op + "_" + elem->cname_identifier();
        return helpers_.add(name, "void " + name + "(" + params + ") { " + statement + " }");
    }

    void store(const mir::Instruction& i) {
        const Type* elem = i.args[0].type->elem;
        const std::string p = value(i.args[0]);
        const std::string from = operand(i.args[1]);
        const std::string t = elem->cname;
        if (i.callee == "atomic_store") {
            call_addresses(memory_helper("astore", elem, t + "* p, const " + t + "* v",
                                         "__atomic_store_n(p, *v, __ATOMIC_SEQ_CST);"),
                           {p, from});
        } else if (i.callee == "volatile_write") {
            call_addresses(memory_helper("vwrite", elem, t + "* p, const " + t + "* v",
                                         "*(volatile " + t + "*)p = *v;"),
                           {p, from});
        } else {
            copy(elem, p, from);
        }
    }

    void pointer(const std::string& to, const mir::Rvalue& r) {
        const Type* elem = r.args[0].type->elem;
        const std::string t = elem->cname;
        const std::string p = value(r.args[0]);
        if (r.op == "read") {
            copy(elem, to, p);
        } else if (r.op == "volatile_read") {
            call_addresses(memory_helper("vread", elem, t + "* out, const " + t + "* p",
                                         "*out = *(const volatile " + t + "*)p;"),
                           {to, p});
        } else if (r.op == "offset") {
            const std::string n = resize(value(r.args[1]), r.args[1].type, 64);
            store_value(element(p, elem, n), to);
        } else if (r.op == "atomic_load") {
            call_addresses(memory_helper("aload", elem, t + "* out, " + t + "* p",
                                         "*out = __atomic_load_n(p, __ATOMIC_SEQ_CST);"),
                           {to, p});
        } else if (r.op == "atomic_add") {
            call_addresses(
                memory_helper("aadd", elem, t + "* out, " + t + "* p, const " + t + "* v",
                              "*out = __atomic_fetch_add(p, *v, __ATOMIC_SEQ_CST);"),
                {to, p, operand(r.args[1])});
        } else {  // compare_exchange
            const std::string expected = operand(r.args[1]);
            call_addresses(
                memory_helper("cas", elem,
                              "bool* out, " + t + "* p, const " + t + "* e, const " + t + "* v",
                              t + " expected = *e; *out = __atomic_compare_exchange_n(p, "
                                  "&expected, *v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);"),
                {to, p, expected, operand(r.args[2])});
        }
    }

    void check(const mir::Instruction& i) {
        const mir::Operand& o = i.args[0];
        const std::string v = value(o);
        switch (i.check) {
            case mir::Instruction::Bounds: {
                const std::string wide = resize(v, o.type, 64);
                const std::string limit = iconst("i64", i.limit);
                panic_if(let("icmp uge " + wide + ", " + limit), i.loc,
                         "array index out of bounds");
                break;
            }
            case mir::Instruction::DivideByZero: {
                const std::string zero = iconst(clif_type(o.type), 0);
                panic_if(let("icmp eq " + v + ", " + zero), i.loc, "division by zero");
                break;
            }
            case mir::Instruction::Shift: {
                const std::string wide = resize(v, o.type, 64);
                const std::string bits = iconst("i64", static_cast<std::uint64_t>(i.target->bits));
                panic_if(let("icmp uge " + wide + ", " + bits), i.loc, "shift amount out of range");
                break;
            }
            case mir::Instruction::FloatRange: {
                const Type* to = i.target;
                const int high = to->bits - (to->is_signed ? 1 : 0);
                const double limit = high == 64 ? 18446744073709551616.0
                                                : static_cast<double>(1ull << high);
                const std::string low =
                    float_constant(o.type->bits, to->is_signed ? -limit : -1.0);
                const std::string above = let(std::string("fcmp ") + (to->is_signed ? "ge " : "gt ") +
                                              v + ", " + low);
                const std::string top = float_constant(o.type->bits, limit);
                const std::string below = let("fcmp lt " + v + ", " + top);
                const std::string fits = let("band " + above + ", " + below);
                const std::string one = iconst("i8", 1);
                panic_if(let("bxor " + fits + ", " + one), i.loc,
                         "float value does not fit in the integer type");
                break;
            }
        }
    }

    void assign(const mir::Instruction& i) {
        const mir::Rvalue& r = i.value;
        const Type* type = i.dest.type();
        const std::string to = address(i.dest);
        switch (r.kind) {
            case mir::Rvalue::Use:
                copy(type, to, operand(r.args[0]));
                break;
            case mir::Rvalue::Unary: {
                const std::string a = value(r.args[0]);
                if (r.op == "not") {
                    const std::string one = iconst("i8", 1);
                    store_value(let("bxor " + a + ", " + one), to);
                } else if (r.op == "~") {
                    store_value(let("bnot " + a), to);
                } else if (type->kind == TypeKind::Float) {
                    store_value(let("fneg " + a), to);
                } else {
                    const std::string zero = iconst(clif_type(type), 0);
                    store_value(type->is_signed ? checked(type, zero, "-", a)
                                                : let("isub " + zero + ", " + a),
                                to);
                }
                break;
            }
            case mir::Rvalue::Binary:
                binary(to, type, r);
                break;
            case mir::Rvalue::Convert:
                store_value(convert(value(r.args[0]), r.args[0].type, type), to);
                break;
            case mir::Rvalue::Closure: {
                const std::string name = "dustw_make_" + r.op;
                for (const auto& target : code_.functions)
                    if (target.name == r.op) helpers_.add(name, emit_c_closure(target, type, true));
                std::vector<std::string> args{to};
                for (const auto& a : r.args) args.push_back(operand(a));
                call_addresses(name, args);
                break;
            }
            case mir::Rvalue::Channel: {
                const std::string name = helpers_.channel_new(type);
                call_addresses(name, {to});
                break;
            }
            case mir::Rvalue::Receive: {
                const std::string name = helpers_.receive(r.args[0].type);
                const std::string channel = operand(r.args[0]);
                call_addresses(name, {to, channel, operand(r.args[1])});
                break;
            }
            case mir::Rvalue::AddressOf:
                store_value(address(r.args[0].place), to);
                break;
            case mir::Rvalue::Pointer:
                pointer(to, r);
                break;
            case mir::Rvalue::Struct:
                for (std::size_t n = 0; n < r.args.size(); ++n) {
                    const std::string field = offset(to, field_offset(type->fields, r.names[n]));
                    copy(r.args[n].type, field, operand(r.args[n]));
                }
                break;
            case mir::Rvalue::Variant: {
                store_value(iconst("i32", static_cast<std::uint64_t>(r.tag)), to);
                if (r.args.empty()) break;
                const Fields& fields = type->variants[static_cast<std::size_t>(r.tag)].second;
                for (std::size_t n = 0; n < r.args.size(); ++n) {
                    const std::string field =
                        offset(to, payload_offset(type) + field_offset(fields, r.names[n]));
                    copy(r.args[n].type, field, operand(r.args[n]));
                }
                break;
            }
            case mir::Rvalue::Array:
                for (std::size_t n = 0; n < r.args.size(); ++n) {
                    const std::string item = offset(to, layout(type->elem).size * n);
                    copy(r.args[n].type, item, operand(r.args[n]));
                }
                break;
            case mir::Rvalue::Repeat:
                repeat(to, type, operand(r.args[0]));
                break;
            case mir::Rvalue::Builtin: {
                const bool located = r.op != "hash_str" && r.op != "hash_int" && r.op != "chr";
                call_c(Helpers::builtin_name(r), "dust_" + r.op, r.args, type, to,
                       located ? &i.loc : nullptr, false);
                break;
            }
            case mir::Rvalue::Concat: {
                const std::string a = operand(r.args[0]);
                call_addresses(helpers_.concat(), {to, a, operand(r.args[1])});
                break;
            }
            case mir::Rvalue::Text: {
                const Type* from = r.args[0].type;
                call_c("dustw_str_" + from->cname, Helpers::text_function(from), r.args, type, to,
                       nullptr, false);
                break;
            }
            case mir::Rvalue::Tag: {
                const std::string tag = let("load.i32 " + operand(r.args[0]));
                store_value(type->bits == 64 ? let("sextend.i64 " + tag) : tag, to);
                break;
            }
            case mir::Rvalue::List: {
                for (const auto& item : r.args)
                    call_addresses(helpers_.push(type), {to, operand(item)});
                break;
            }
            case mir::Rvalue::Len: {
                const Type* of = r.args[0].type;
                const std::string length =
                    let("load.i64 " + offset(operand(r.args[0]), field_offset_of_length(of)));
                store_value(type->bits == 64
                                ? length
                                : let("ireduce." + clif_type(type) + " " + length),
                            to);
                break;
            }
            case mir::Rvalue::Pop: {
                const std::string name = helpers_.pop(r.args[0].type);
                const std::string from = operand(r.args[0]);
                const auto at = where(i.loc);
                call(name, "i64, i64, i64, i32",
                     to + ", " + from + ", " + at.first + ", " + at.second);
                break;
            }
            case mir::Rvalue::Clone: {
                const std::string name = helpers_.clone(type);
                call_addresses(name, {to, address(r.args[0].place)});
                break;
            }
        }
    }

    // Both str and List keep the length after the data pointer.
    static std::uint64_t field_offset_of_length(const Type*) { return 8; }

    void repeat(const std::string& to, const Type* type, const std::string& item) {
        const std::string name = slot(8, 8);
        const std::string counter = let("stack_addr.i64 " + name);
        store_value(iconst("i64", 0), counter);
        const std::string head = new_block(), fill = new_block(), done = new_block();
        line("jump " + head);
        start(head);
        const std::string i = let("load.i64 " + counter);
        const std::string length = iconst("i64", type->length);
        line("brif " + let("icmp ult " + i + ", " + length) + ", " + fill + ", " + done);
        start(fill);
        const std::string at = element(to, type->elem, i);
        if (type->elem->owns) call_addresses(helpers_.clone(type->elem), {at, item});
        else copy(type->elem, at, item);
        const std::string one = iconst("i64", 1);
        store_value(let("iadd " + i + ", " + one), counter);
        line("jump " + head);
        start(done);
    }

    std::string convert(const std::string& v, const Type* from, const Type* to) {
        const bool from_float = from->kind == TypeKind::Float;
        if (to->kind == TypeKind::Pointer)
            return from->kind == TypeKind::Pointer ? v : resize(v, from, 64);
        if (from->kind == TypeKind::Pointer)
            return to->bits == 64 ? v : let("ireduce." + clif_type(to) + " " + v);
        if (to->kind == TypeKind::Float) {
            if (from_float) {
                if (from->bits == to->bits) return v;
                return let((from->bits < to->bits ? "fpromote." : "fdemote.") + clif_type(to) + " " +
                           v);
            }
            const std::string wide = resize(v, from, 64);
            return let(std::string(from->is_signed ? "fcvt_from_sint." : "fcvt_from_uint.") +
                       clif_type(to) + " " + wide);
        }
        if (to->kind == TypeKind::Bool) {
            if (from->kind == TypeKind::Bool) return v;
            if (from_float) {
                const std::string zero = float_constant(from->bits, 0.0);
                return let("fcmp ne " + v + ", " + zero);
            }
            const std::string zero = iconst(clif_type(from), 0);
            return let("icmp ne " + v + ", " + zero);
        }
        if (from_float) {
            const std::string wide =
                let(std::string(to->is_signed ? "fcvt_to_sint.i64 " : "fcvt_to_uint.i64 ") + v);
            return to->bits == 64 ? wide : let("ireduce." + clif_type(to) + " " + wide);
        }
        return resize(v, from, to->bits);
    }

    void binary(const std::string& to, const Type* type, const mir::Rvalue& r) {
        const std::string& op = r.op;
        const Type* of = r.args[0].type;
        const bool comparison = op == "==" || op == "!=" || op == "<" || op == ">" || op == "<=" ||
                                op == ">=";
        auto predicate = [&](bool is_signed) -> std::string {
            if (op == "==") return "eq";
            if (op == "!=") return "ne";
            const std::string s = is_signed ? "s" : "u";
            if (op == "<") return s + "lt";
            if (op == ">") return s + "gt";
            return s + (op == "<=" ? "le" : "ge");
        };

        if (of->kind == TypeKind::Str || of->kind == TypeKind::Function) {
            const std::string a = operand(r.args[0]), b = operand(r.args[1]);
            const std::string helper =
                of->kind == TypeKind::Str ? helpers_.compare() : helpers_.compare_values(of);
            const std::string order = call(helper, "i64, i64", a + ", " + b, "i32");
            const std::string zero = iconst("i32", 0);
            store_value(let("icmp " + predicate(true) + " " + order + ", " + zero), to);
            return;
        }

        const std::string a = value(r.args[0]);
        const std::string b = value(r.args[1]);
        if (of->kind == TypeKind::Float) {
            if (comparison) {
                const std::string kind = op == "==" ? "eq"
                                         : op == "!=" ? "ne"
                                         : op == "<"  ? "lt"
                                         : op == ">"  ? "gt"
                                         : op == "<=" ? "le"
                                                      : "ge";
                store_value(let("fcmp " + kind + " " + a + ", " + b), to);
                return;
            }
            const std::string name = op == "+"   ? "fadd"
                                     : op == "-" ? "fsub"
                                     : op == "*" ? "fmul"
                                                 : "fdiv";
            store_value(let(name + " " + a + ", " + b), to);
            return;
        }
        if (comparison) {
            store_value(let("icmp " + predicate(of->is_signed) + " " + a + ", " + b), to);
            return;
        }
        if ((op == "/" || op == "%") && type->is_signed) {
            // MIN / -1 overflows and traps; it is defined as wrapping.
            const std::string all_ones = iconst(clif_type(of), ~std::uint64_t{0});
            const std::string minus = let("icmp eq " + b + ", " + all_ones);
            const std::string one = iconst(clif_type(of), 1);
            const std::string safe = let("select " + minus + ", " + one + ", " + b);
            std::string result =
                let(std::string(op == "/" ? "sdiv " : "srem ") + a + ", " + safe);
            if (op == "/") {
                // MIN / -1 does not fit.
                const std::string low =
                    iconst(clif_type(of), ~std::uint64_t{0} << (type->bits - 1));
                const std::string at_low = let("icmp eq " + a + ", " + low);
                panic_if(let("band " + minus + ", " + at_low), at_, "integer overflow");
                const std::string zero = iconst(clif_type(of), 0);
                const std::string negated = let("isub " + zero + ", " + a);
                result = let("select " + minus + ", " + negated + ", " + result);
            }
            store_value(result, to);
            return;
        }
        if ((op == "+" || op == "-" || op == "*") && type->is_signed) {
            store_value(checked(type, a, op, b), to);
            return;
        }
        const std::string name = op == "+"                  ? "iadd"
                                 : op == "-"                ? "isub"
                                 : op == "*"                ? "imul"
                                 : op == "/"                ? "udiv"
                                 : op == "%"                ? "urem"
                                 : op == "<<"               ? "ishl"
                                 : op == ">>"               ? type->is_signed ? "sshr" : "ushr"
                                 : op == "&" || op == "and" ? "band"
                                 : op == "|" || op == "or"  ? "bor"
                                                            : "bxor";
        store_value(let(name + " " + a + ", " + b), to);
    }

    void terminator(const mir::Terminator& t) {
        auto block = [](int n) { return "block" + std::to_string(n + 1); };
        switch (t.kind) {
            case mir::Terminator::Goto:
                line("jump " + block(t.then));
                break;
            case mir::Terminator::Branch: {
                const std::string c = value(t.value);
                line("brif " + c + ", " + block(t.then) + ", " + block(t.otherwise));
                break;
            }
            case mir::Terminator::Return:
                if (t.has_value) copy(f_->result, result_, operand(t.value));
                line("return");
                break;
            case mir::Terminator::Unreachable:
            case mir::Terminator::None: {
                const std::string file = symbol(text("?"));
                panic(file, iconst("i32", 0), "unreachable code reached");
                break;
            }
        }
    }
};

}  // namespace

ClifOutput emit_clif(const Program& program, const mir::Program& code,
                     const std::vector<std::string>& files, bool windows) {
    return Emitter(program, code, files, windows).run();
}

}  // namespace dust
