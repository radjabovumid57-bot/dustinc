#include "loader.hpp"

#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

#include "lexer.hpp"
#include "parser.hpp"

namespace dust {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxModules = 1000;

struct Loader {
    fs::path root;  // directory of the main file; imports are relative to it
    std::vector<SourceFile>& files;
    std::vector<fs::path> extra;  // --sdk directories, searched after the root
    Program program;
    std::map<std::string, int> loaded;  // dotted name -> module, -1 while loading

    static bool read(const fs::path& path, std::string& text) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        std::ostringstream buffer;
        buffer << in.rdbuf();
        text = buffer.str();
        return true;
    }

    // Parses one file and, first, everything it imports.
    int add(const std::string& name, std::string file_name, std::string text,
            const fs::path& location) {
        const int index = static_cast<int>(program.modules.size());
        const std::u8string full = fs::absolute(location).lexically_normal().generic_u8string();
        files.push_back(
            {std::move(file_name), std::move(text), std::string(full.begin(), full.end())});
        Module module = parse(lex(files.back().text, index));
        module.name = name;
        program.modules.emplace_back();  // reserve the index
        for (Import& i : module.imports) i.module = import(i);
        program.modules[static_cast<std::size_t>(index)] = std::move(module);
        program.order.push_back(index);
        return index;
    }

    int import(const Import& i) {
        std::string name;
        fs::path relative;
        for (const std::string& part : i.path) {
            name += (name.empty() ? "" : ".") + part;
            relative /= part;
        }
        relative += ".dust";
        auto found = loaded.find(name);
        if (found != loaded.end()) {
            if (found->second < 0) fail(i.loc, "modules import each other: '" + name + "'");
            return found->second;
        }
        std::string text;
        fs::path location = root / relative;
        bool found_file = read(location, text);
        for (std::size_t n = 0; !found_file && n < extra.size(); ++n)
            found_file = read(location = extra[n] / relative, text);
        if (!found_file)
            fail(i.loc, "cannot find module '" + name + "' (" + relative.generic_string() + ")");
        if (program.modules.size() >= kMaxModules) fail(i.loc, "too many modules");
        loaded[name] = -1;
        const int index = add(name, relative.generic_string(), std::move(text), location);
        return loaded[name] = index;
    }
};

}  // namespace

Program load(const fs::path& main_file, std::vector<SourceFile>& files,
             const std::vector<fs::path>& search, const fs::path& text_from) {
    Loader loader{main_file.parent_path(), files, search, {}, {}};
    std::string text;
    const fs::path& source = text_from.empty() ? main_file : text_from;
    if (!Loader::read(source, text))
        throw std::runtime_error("cannot open " + source.string());
    loader.add("", main_file.filename().string(), std::move(text), main_file);
    return std::move(loader.program);
}

}  // namespace dust
