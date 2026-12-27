// The borrow checker. It works on MIR, so branches and loops need no special
// cases. Two rules:
//   1. a value that was moved away cannot be used until it is assigned again;
//   2. while something borrows a variable, the variable cannot be moved,
//      changed or freed. A borrow lasts until its last use.
#include <map>
#include <set>

#include "mir_passes.hpp"

namespace dust::mir {
namespace {

using Set = std::set<int>;

struct Effect {
    Set reads;    // locals whose value is needed
    Set moves;    // locals that give their value away
    Set changes;  // locals that are written, moved, lent as inout or freed
    int defines = -1;  // local that gets a whole new value
};

void read(const Place& p, Effect& e) {
    if (p.local >= 0) e.reads.insert(p.local);
    for (const Projection& step : p.path)
        if (step.kind == Projection::Index) e.reads.insert(step.local);
}

void use(const Operand& o, Effect& e) {
    if (o.kind == Operand::Const) return;
    read(o.place, e);
    if (o.place.local < 0) return;
    if (o.kind == Operand::Move) {
        e.moves.insert(o.place.local);
        e.changes.insert(o.place.local);
    }
    if (o.kind == Operand::Ref) e.changes.insert(o.place.local);
}

Effect effect(const Instruction& i) {
    Effect e;
    if (i.kind == Instruction::Drop) {
        if (i.dest.local >= 0) e.changes.insert(i.dest.local);
        return e;  // freeing something already moved away is fine
    }
    for (const Operand& o : i.value.args) use(o, e);
    for (const Operand& o : i.args) use(o, e);
    if (i.kind == Instruction::Assign || i.has_dest) {
        if (i.dest.path.empty()) e.defines = i.dest.local;
        else read(i.dest, e);
        if (i.dest.local >= 0) e.changes.insert(i.dest.local);
    }
    return e;
}

class Checker {
public:
    explicit Checker(const Function& f) : f_(f) {}

    void run() {
        collect_loans();
        moves();
        loans();
    }

private:
    const Function& f_;
    std::map<int, Set> roots_;  // borrowing local -> the variables it borrows

    const Local& local(int i) const { return f_.locals[static_cast<std::size_t>(i)]; }

    // Whether one of these variables is borrowed by a 'for' loop over it.
    bool walked(const Set& roots) const {
        for (std::size_t n = 0; n < f_.locals.size(); ++n) {
            const auto view = roots_.find(static_cast<int>(n));
            if (!f_.locals[n].walked || view == roots_.end()) continue;
            for (int r : view->second)
                if (roots.count(r)) return true;
        }
        return false;
    }

    std::string named(int i) const {
        return local(i).name.empty() ? "a temporary value" : "'" + local(i).name + "'";
    }

    void collect_loans() {
        for (bool changed = true; changed;) {
            changed = false;
            for (const Block& b : f_.blocks)
                for (const Instruction& i : b.code) {
                    if (i.kind != Instruction::Assign || !i.dest.path.empty()) continue;
                    const int to = i.dest.local;
                    if (to < 0 || !local(to).borrowed || i.value.kind != Rvalue::Use) continue;
                    const Operand& from = i.value.args[0];
                    if (from.kind != Operand::Copy || from.place.local < 0) continue;
                    Set add{from.place.local};
                    add.insert(roots_[from.place.local].begin(), roots_[from.place.local].end());
                    for (int r : add) changed = roots_[to].insert(r).second || changed;
                }
        }
    }

    std::vector<int> successors(const Block& b) const {
        std::vector<int> next;
        for (int n : {b.end.then, b.end.otherwise})
            if (n >= 0) next.push_back(n);
        return next;
    }

    // Forward: which locals may have been moved away.
    void moves() {
        std::vector<Set> in(f_.blocks.size());
        auto walk = [&](const Block& b, Set& moved, bool report) {
            for (const Instruction& i : b.code) {
                const Effect e = effect(i);
                if (report)
                    for (int l : e.reads)
                        if (moved.count(l))
                            fail(i.loc, named(l) + " is used after it was moved");
                for (int l : e.moves) moved.insert(l);
                if (e.defines >= 0) moved.erase(e.defines);
            }
            if (report && b.end.has_value && b.end.value.kind != Operand::Const &&
                moved.count(b.end.value.place.local))
                fail(b.end.loc, named(b.end.value.place.local) + " is used after it was moved");
        };
        for (bool changed = true; changed;) {
            changed = false;
            for (std::size_t n = 0; n < f_.blocks.size(); ++n) {
                Set out = in[n];
                walk(f_.blocks[n], out, false);
                for (int next : successors(f_.blocks[n]))
                    for (int l : out)
                        changed = in[static_cast<std::size_t>(next)].insert(l).second || changed;
            }
        }
        for (std::size_t n = 0; n < f_.blocks.size(); ++n) {
            Set moved = in[n];
            walk(f_.blocks[n], moved, true);
        }
    }

    // Backward: which borrows are still going to be used, then look for changes.
    void loans() {
        std::vector<Set> in(f_.blocks.size());
        auto walk = [&](std::size_t n, Set live, bool report) {
            const Block& b = f_.blocks[n];
            if (b.end.has_value && b.end.value.kind != Operand::Const)
                live.insert(b.end.value.place.local);
            for (std::size_t at = b.code.size(); at > 0; --at) {
                const Instruction& i = b.code[at - 1];
                const Effect e = effect(i);
                if (e.defines >= 0) live.erase(e.defines);
                live.insert(e.reads.begin(), e.reads.end());
                if (!report) continue;
                for (int borrower : live) {
                    auto loan = roots_.find(borrower);
                    if (loan == roots_.end()) continue;
                    for (int root : loan->second)
                        if (e.changes.count(root))
                            fail(i.loc, "cannot change or move " + named(root) +
                                            (walked(loan->second)
                                                 ? " while a 'for' loop is going through it"
                                                 : " while it is borrowed"));
                }
            }
            return live;
        };
        auto after = [&](std::size_t n) {
            Set live;
            for (int next : successors(f_.blocks[n]))
                live.insert(in[static_cast<std::size_t>(next)].begin(),
                            in[static_cast<std::size_t>(next)].end());
            return live;
        };
        for (bool changed = true; changed;) {
            changed = false;
            for (std::size_t n = f_.blocks.size(); n > 0; --n) {
                Set live = walk(n - 1, after(n - 1), false);
                if (live != in[n - 1]) {
                    in[n - 1] = std::move(live);
                    changed = true;
                }
            }
        }
        for (std::size_t n = 0; n < f_.blocks.size(); ++n) walk(n, after(n), true);
    }
};

}  // namespace

void borrow_check(const Function& function) { Checker(function).run(); }

}  // namespace dust::mir
