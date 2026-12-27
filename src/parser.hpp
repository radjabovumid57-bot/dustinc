#pragma once
#include <vector>

#include "ast.hpp"
#include "lexer.hpp"

namespace dust {

Module parse(const std::vector<Token>& tokens);

}  // namespace dust
