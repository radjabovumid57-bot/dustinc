#pragma once
#include <memory>

#include "ast.hpp"

namespace dust {

// A deep copy of a function as parsed. The checker annotates the tree, so every
// instance of a generic needs a copy of its own.
std::unique_ptr<Function> clone(const Function& f);

}  // namespace dust
