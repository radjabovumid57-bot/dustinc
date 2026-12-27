#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace dust {

constexpr const char* kProjectFile = "dustinc.project";

struct Project {
    std::string name;
    std::string version;            // empty: none declared
    std::filesystem::path main;     // absolute
    std::string backend;            // empty: the default
    std::vector<std::filesystem::path> search;  // sdk and dependency directories
    std::vector<std::string> libraries;
};

// Reads dustinc.project in `dir` and in every package it depends on.
// Throws std::runtime_error that names the file and line.
Project load_project(const std::filesystem::path& dir);

// Creates `dir` with a project file and a first program. Refuses to touch a
// directory that already holds either.
void create_project(const std::filesystem::path& dir);

}  // namespace dust
