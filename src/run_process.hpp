#pragma once
#include <filesystem>
#include <vector>

namespace dust {

using Arg = std::filesystem::path::string_type;

// Runs a program and waits for it. Returns its exit code, or -1 if it could
// not be started. An empty cwd keeps the current directory.
int run_process(const std::vector<Arg>& args, const std::filesystem::path& cwd);

}  // namespace dust
