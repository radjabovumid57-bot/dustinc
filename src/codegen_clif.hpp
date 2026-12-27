#pragma once
#include <string>
#include <vector>

#include "checker.hpp"
#include "mir.hpp"

namespace dust {

// The two files of one Cranelift build.
struct ClifOutput {
    std::string clif;     // every dustinc function, read by dustinc-clif
    std::string support;  // C: the runtime, types, constants, globals and helpers
};

// Cranelift IR has no data definitions, so constants and globals are C objects.
ClifOutput emit_clif(const Program& program, const mir::Program& code,
                     const std::vector<std::string>& files, bool windows);

}  // namespace dust
