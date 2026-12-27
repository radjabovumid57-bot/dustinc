#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "diagnostic.hpp"

namespace dust {

enum class Tok { Name, Int, Float, String, Punct, Newline, Indent, Dedent, End };

struct Token {
    Tok kind = Tok::End;
    std::string text;      // name, punctuation, float spelling or decoded string
    std::uint64_t value = 0;
    Loc loc;
};

std::vector<Token> lex(const std::string& source, int file);

}  // namespace dust
