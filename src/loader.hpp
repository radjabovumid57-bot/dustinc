#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "checker.hpp"

namespace dust {

struct SourceFile {
    std::string name;  // relative to the main file, for messages
    std::string text;
    std::string path;  // absolute, UTF-8, for debug information
};

// Reads the main file and everything it imports. `files` is filled as files are
// read, so that it can be used to report an error thrown from here.
Program load(const std::filesystem::path& main_file, std::vector<SourceFile>& files,
             const std::vector<std::filesystem::path>& search = {},
             // where to read the main file's text from, if not from main_file itself
             const std::filesystem::path& text_from = {});

}  // namespace dust
