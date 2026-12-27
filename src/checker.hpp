#pragma once
#include <memory>
#include <string>
#include <vector>

#include "ast.hpp"
#include "types.hpp"

namespace dust {

struct Program {
    std::vector<Module> modules;  // modules[0] is the main file
    std::vector<int> order;       // imported modules before the ones importing them
    std::vector<std::unique_ptr<Type>> types;  // owns every type
    std::vector<const Type*> aggregates;       // each one after the types it contains
    std::vector<std::unique_ptr<Function>> instances;  // copies of generic functions and methods
};

// Infers and verifies types; annotates the AST. Throws CompileError.
void check(Program& program);

}  // namespace dust
