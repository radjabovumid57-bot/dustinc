#pragma once
#include <string>
#include <vector>

#include "checker.hpp"
#include "mir.hpp"

namespace dust {

// The two files of one LLVM build, to be compiled together by clang.
struct LlvmOutput {
    std::string ir;       // every dustinc function, translated from MIR
    std::string support;  // C: the runtime, types and one helper per thing the IR calls
};

// Every value crosses between the IR and C by pointer, so neither side depends
// on how a platform passes structs or bools.
LlvmOutput emit_llvm(const Program& program, const mir::Program& code,
                     const std::vector<std::string>& files);

}  // namespace dust
