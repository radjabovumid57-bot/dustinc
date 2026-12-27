// Structural checks plus definite initialization: no local is read before it has
// been written on every path that leads there.
#include <vector>

#include "mir_passes.hpp"

namespace dust::mir {
namespace {

using Set = std::vector<char>;  // one flag per local: certainly initialized

class Verifier {
public:
    explicit Verifier(const Function& f) : f_(f) {}

    std::string run() {
        structure();
        if (error_.empty()) types();
        if (error_.empty()) initialization();
        return error_.empty() ? "" : f_.source + ": " + error_;
    }

private:
    const Function& f_;
    std::string error_;

    void broken(const std::string& what) {
        if (error_.empty()) error_ = what;
    }

    bool valid_local(int i) const { return i >= 0 && i < static_cast<int>(f_.locals.size()); }
    bool valid_block(int i) const { return i >= 0 && i < static_cast<int>(f_.blocks.size()); }

    void place(const Place& p) {
        if (p.local >= 0 ? !valid_local(p.local) : p.global.empty()) return broken("bad place");
        for (const Projection& step : p.path)
            if (step.kind == Projection::Index && !valid_local(step.local))
                return broken("bad index local");
        if (!p.base || !p.type()) broken("place without a type");
    }

    void operand(const Operand& o) {
        if (o.kind != Operand::Const) place(o.place);
        if (!o.type) broken("operand without a type");
    }

    void structure() {
        if (f_.blocks.empty()) return broken("no blocks");
        if (f_.params > static_cast<int>(f_.locals.size())) return broken("missing parameters");
        for (const Block& b : f_.blocks) {
            for (const Instruction& i : b.code) {
                if (i.kind == Instruction::Assign || i.kind == Instruction::Drop || i.has_dest)
                    place(i.dest);
                for (const Operand& o : i.value.args) operand(o);
                for (const Operand& o : i.args) operand(o);
            }
            const Terminator& t = b.end;
            if (t.kind == Terminator::None) return broken("block without a terminator");
            if (t.has_value) operand(t.value);
            if (t.kind == Terminator::Goto && !valid_block(t.then)) return broken("bad jump");
            if (t.kind == Terminator::Branch &&
                (!t.has_value || !valid_block(t.then) || !valid_block(t.otherwise)))
                return broken("bad branch");
        }
    }

    void types() {
        for (const Block& b : f_.blocks) {
            for (const Instruction& i : b.code) {
                if (i.kind != Instruction::Assign) continue;
                if (i.value.kind == Rvalue::Use && i.value.args[0].type != i.dest.type())
                    broken("assignment between different types");
                // A newly made value must have an owner, or it is never freed.
                const bool makes = i.value.kind != Rvalue::Use &&
                                   i.value.kind != Rvalue::Pointer;
                if (makes && i.dest.type()->owns && i.dest.path.empty() && i.dest.local >= 0 &&
                    f_.locals[static_cast<std::size_t>(i.dest.local)].borrowed)
                    broken("a new value has no owner");
                // An owned value is moved, or else only borrowed: never duplicated.
                for (const Operand& o : i.value.args)
                    if (o.kind == Operand::Copy && o.type->owns && i.value.kind == Rvalue::Use &&
                        !(i.dest.local >= 0 &&
                          f_.locals[static_cast<std::size_t>(i.dest.local)].borrowed))
                        broken("an owned value is copied");
            }
            if (b.end.kind == Terminator::Branch && b.end.value.type->kind != TypeKind::Bool)
                broken("branch on a value that is not bool");
            if (b.end.kind == Terminator::Return) {
                const bool returns = f_.result && f_.result->kind != TypeKind::Void;
                if (returns != b.end.has_value) broken("return does not match the result type");
                else if (returns && b.end.value.type != f_.result) broken("wrong return type");
            }
        }
    }

    // ---- definite initialization ----

    // Reading a place reads its variable and every index in the path.
    void read(const Place& p, const Set& ready, bool report) {
        if (!report) return;
        if (p.local >= 0 && !ready[static_cast<std::size_t>(p.local)])
            broken("local _" + std::to_string(p.local) + " is read before it is written");
        indices(p, ready, report);
    }

    void indices(const Place& p, const Set& ready, bool report) {
        for (const Projection& step : p.path)
            if (report && step.kind == Projection::Index &&
                !ready[static_cast<std::size_t>(step.local)])
                broken("index _" + std::to_string(step.local) + " is read before it is written");
    }

    void write(const Place& p, Set& ready, bool report) {
        indices(p, ready, report);
        if (p.path.empty()) {
            if (p.local >= 0) ready[static_cast<std::size_t>(p.local)] = 1;
        } else {
            read(p, ready, report);  // writing a part needs the whole to exist
        }
    }

    void walk(const Block& b, Set& ready, bool report) {
        for (const Instruction& i : b.code) {
            for (const Operand& o : i.value.args)
                if (o.kind != Operand::Const) read(o.place, ready, report);
            for (const Operand& o : i.args)
                if (o.kind != Operand::Const) read(o.place, ready, report);
            if (i.kind == Instruction::Assign || i.has_dest) write(i.dest, ready, report);
            // A freed value is gone: reading it again would be a compiler bug.
            if (i.kind == Instruction::Drop && i.dest.local >= 0 && i.dest.path.empty())
                ready[static_cast<std::size_t>(i.dest.local)] = 0;
        }
        if (b.end.has_value && b.end.value.kind != Operand::Const)
            read(b.end.value.place, ready, report);
    }

    void initialization() {
        // Start from "everything is initialized" and take away until stable.
        const std::size_t locals = f_.locals.size();
        std::vector<Set> in(f_.blocks.size(), Set(locals, 1));
        in[0].assign(locals, 0);
        for (int i = 0; i < f_.params; ++i) in[0][static_cast<std::size_t>(i)] = 1;
        bool changed = true;
        while (changed) {
            changed = false;
            for (std::size_t b = 0; b < f_.blocks.size(); ++b) {
                Set out = in[b];
                walk(f_.blocks[b], out, false);
                const Terminator& t = f_.blocks[b].end;
                for (int next : {t.then, t.otherwise}) {
                    if (next < 0) continue;
                    Set& target = in[static_cast<std::size_t>(next)];
                    for (std::size_t l = 0; l < locals; ++l)
                        if (target[l] && !out[l]) {
                            target[l] = 0;
                            changed = true;
                        }
                }
            }
        }
        for (std::size_t b = 0; b < f_.blocks.size(); ++b) {
            Set ready = in[b];
            walk(f_.blocks[b], ready, true);
        }
    }
};

}  // namespace

std::string verify(const Function& function) { return Verifier(function).run(); }

}  // namespace dust::mir
