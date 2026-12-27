// Hands the verifier broken MIR and checks that each case is rejected.
#include <iostream>

#include "mir_passes.hpp"

using namespace dust;

int main() {
    Type nothing, boolean, number;
    boolean.kind = TypeKind::Bool;
    number.kind = TypeKind::Int;

    auto base = [&] {
        mir::Function f;
        f.source = "test";
        f.result = &nothing;
        f.locals.push_back({&number, "", false});
        f.locals.push_back({&number, "", false});
        f.blocks.resize(1);
        f.blocks[0].end.kind = mir::Terminator::Return;
        return f;
    };
    auto place = [&](int local) {
        mir::Place p;
        p.local = local;
        p.base = &number;
        return p;
    };
    auto copy = [&](int to, int from) {
        mir::Instruction i;
        i.dest = place(to);
        mir::Operand o;
        o.kind = mir::Operand::Copy;
        o.place = place(from);
        o.type = &number;
        i.value.args.push_back(o);
        return i;
    };
    auto set = [&](int to) {
        mir::Instruction i = copy(to, 0);
        i.value.args[0].kind = mir::Operand::Const;
        return i;
    };

    int failed = 0;
    auto expect = [&](const mir::Function& f, const std::string& wanted) {
        const std::string got = mir::verify(f);
        if (wanted.empty() ? got.empty() : got.find(wanted) != std::string::npos) return;
        std::cerr << "wanted '" << wanted << "', got '" << got << "'\n";
        ++failed;
    };

    mir::Function good = base();
    good.blocks[0].code = {set(0), copy(1, 0)};
    expect(good, "");

    mir::Function early = base();
    early.blocks[0].code = {copy(1, 0)};
    expect(early, "read before it is written");

    // Written on one branch only, then read where both meet.
    mir::Function half = base();
    half.blocks.resize(4);
    half.blocks[0].end.kind = mir::Terminator::Branch;
    half.blocks[0].end.has_value = true;
    half.blocks[0].end.value.type = &boolean;
    half.blocks[0].end.then = 1;
    half.blocks[0].end.otherwise = 2;
    half.blocks[1].code = {set(0)};
    for (int b : {1, 2}) {
        half.blocks[static_cast<std::size_t>(b)].end.kind = mir::Terminator::Goto;
        half.blocks[static_cast<std::size_t>(b)].end.then = 3;
    }
    half.blocks[3].code = {copy(1, 0)};
    half.blocks[3].end.kind = mir::Terminator::Return;
    expect(half, "read before it is written");
    half.blocks[2].code = {set(0)};
    expect(half, "");

    mir::Function freed = base();
    mir::Instruction drop;
    drop.kind = mir::Instruction::Drop;
    drop.dest = place(0);
    freed.blocks[0].code = {set(0), drop, copy(1, 0)};
    expect(freed, "read before it is written");

    mir::Function open = base();
    open.blocks[0].end.kind = mir::Terminator::None;
    expect(open, "without a terminator");

    mir::Function jump = base();
    jump.blocks[0].end.kind = mir::Terminator::Goto;
    jump.blocks[0].end.then = 7;
    expect(jump, "bad jump");

    return failed;
}
