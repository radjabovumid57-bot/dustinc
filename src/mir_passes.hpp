#pragma once
#include <string>

#include "checker.hpp"
#include "mir.hpp"

namespace dust::mir {

// Builds MIR from a program that passed the checker.
Program lower(const dust::Program& program);

// Rejects use of a moved value and changes to a borrowed one. Throws CompileError.
void borrow_check(const Function& function);

// Rejects what would let two threads reach the same data. Throws CompileError.
void check_threads(const dust::Program& program, const Program& code);

// Returns a description of the first broken rule, or an empty string. A failure
// means a bug in the compiler, not in the user's program.
std::string verify(const Function& function);

// Readable text form, for "dustinc emit-mir".
std::string print(const Program& program);

}  // namespace dust::mir
