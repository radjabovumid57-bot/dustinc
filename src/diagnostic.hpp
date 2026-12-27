#pragma once
#include <string>
#include <vector>

namespace dust {

struct Loc {
    int line = 1;
    int col = 1;
    int file = 0;  // index into the list of source files
};

// An error in the user's program.
struct CompileError {
    Loc loc;
    std::string message;
};

// What a phase throws when it could go on after an error and found several.
struct CompileErrors {
    std::vector<CompileError> list;
};

constexpr std::size_t kMaxErrors = 20;

[[noreturn]] inline void fail(Loc loc, std::string message) {
    throw CompileError{loc, std::move(message)};
}

}  // namespace dust
