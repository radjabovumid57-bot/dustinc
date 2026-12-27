#pragma once
#include <string>
#include <vector>

#include "checker.hpp"
#include "mir.hpp"

namespace dust {

// Emits a single self-contained C99 translation unit.
// `files` holds the source file names, used in panic messages.
// The runtime, C declarations and types, without any code.
std::string emit_c_prelude(const Program& program);
// The global variables as C definitions that other object files can see.
std::string emit_c_globals(const Program& program);
// The C helper that starts `target` in a new thread. With by_address the helper
// takes pointers and `target` has the pointer signature of the IR backends.
std::string emit_c_spawn(const mir::Function& target, const Type* task, bool by_address);
// The C half of a closure: what it captured, the function that unpacks it, and
// the one that builds the value.
std::string emit_c_closure(const mir::Function& target, const Type* fn, bool by_address);
// The bytes as a C string literal.
std::string c_string(const std::string& text);

std::string emit_c(const Program& program, const mir::Program& code,
                   const std::vector<std::string>& files, bool freestanding,
                   const std::vector<std::string>& debug_paths = {}, bool heap = false);

}  // namespace dust
