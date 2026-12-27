#include "project.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <set>
#include <stdexcept>

#include "run_process.hpp"

namespace dust {
namespace {

namespace fs = std::filesystem;

// The file is UTF-8, whatever the code page of the system is.
fs::path from_utf8(const std::string& text) {
    return fs::path(std::u8string(text.begin(), text.end()));
}
std::string to_utf8(const fs::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::string trim(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r");
    if (first == std::string::npos) return "";
    return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

bool good_name(const std::string& name) {
    return !name.empty() && std::all_of(name.begin(), name.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

// "1.2.3": three dot-separated non-negative integers, nothing else.
bool good_version(const std::string& v) {
    int dots = 0;
    bool digit = false;
    for (unsigned char c : v) {
        if (c == '.') {
            if (!digit) return false;
            ++dots;
            digit = false;
            continue;
        }
        if (!std::isdigit(c)) return false;
        digit = true;
    }
    return digit && dots == 2;
}

bool looks_like_url(const std::string& s) {
    return s.find("://") != std::string::npos || s.rfind("git@", 0) == 0;
}

// Splits "path-or-url[@rev]" on the '@' in its last path segment, so an
// ssh-style "git@host:user/repo.git" is not mistaken for a revision marker.
std::pair<std::string, std::string> split_rev(const std::string& value) {
    const auto slash = value.find_last_of("/\\");
    const auto at = value.find('@', slash == std::string::npos ? 0 : slash);
    if (at == std::string::npos) return {value, ""};
    return {value.substr(0, at), value.substr(at + 1)};
}

std::string safe_name(const std::string& s) {
    std::string out;
    for (unsigned char c : s) out += std::isalnum(c) || c == '.' || c == '-' ? (char)c : '_';
    return out;
}

// A short, deterministic stand-in for a string that may be long or carry
// unicode, so a cache directory name never risks Windows' path length limit.
std::string short_hash(const std::string& s) {
    std::uint64_t h = 1469598103934665603ull;  // FNV-1a, 64-bit
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
    return hex;
}

fs::path cache_root() {
#ifdef _WIN32
    if (const char* local = std::getenv("LOCALAPPDATA"))
        return fs::path(local) / "dustinc" / "packages";
#else
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"))
        return fs::path(xdg) / "dustinc" / "packages";
    if (const char* home = std::getenv("HOME"))
        return fs::path(home) / ".cache" / "dustinc" / "packages";
#endif
    return fs::temp_directory_path() / "dustinc" / "packages";
}

// Clones a git repository into a cache directory keyed by its URL and the
// revision asked for, and checks out that revision; reused on a later call
// with the same url and rev. `bad` throws, naming what went wrong.
fs::path fetch_remote(const std::string& url, const std::string& rev,
                      const std::function<void(const std::string&)>& bad) {
    static bool quieted = false;
    if (!quieted) {  // a private repository must fail, not hang asking for credentials
        quieted = true;
#ifdef _WIN32
        _putenv("GIT_TERMINAL_PROMPT=0");
#else
        setenv("GIT_TERMINAL_PROMPT", "0", 1);
#endif
    }
    const auto last_slash = url.find_last_of("/\\");
    std::string prefix =
        safe_name(last_slash == std::string::npos ? url : url.substr(last_slash + 1));
    if (prefix.size() > 40) prefix.resize(40);
    if (prefix.empty()) prefix = "package";
    const fs::path cache = cache_root() / (prefix + "-" + short_hash(url + '@' + rev));
    if (fs::is_directory(cache)) return cache;
    fs::create_directories(cache.parent_path());
    const fs::path partial = cache.parent_path() / (cache.filename().string() + ".partial");
    fs::remove_all(partial);
    if (run_process({fs::path("git").native(), fs::path("clone").native(),
                     fs::path("--quiet").native(), from_utf8(url).native(), partial.native()},
                    {}) != 0) {
        fs::remove_all(partial);
        bad("cannot clone " + url);
    }
    if (!rev.empty() && run_process({fs::path("git").native(), fs::path("-C").native(),
                                     partial.native(), fs::path("checkout").native(),
                                     fs::path("--quiet").native(), from_utf8(rev).native()},
                                    {}) != 0) {
        fs::remove_all(partial);
        bad("cannot check out '" + rev + "' in " + url);
    }
    fs::rename(partial, cache);
    return cache;
}

struct Reader {
    Project project;
    std::set<fs::path> open, done;  // packages being read and already read

    // `expected_version`, from the depending package's own "depend = ...@X"
    // line, is checked against this package's own "version" key, if either
    // is given: a local dependency can pin an exact version this way.
    void add(const fs::path& dir, const std::string& expected_version = "") {
        const fs::path file = dir / kProjectFile;
        std::ifstream in(file, std::ios::binary);
        if (!in) throw std::runtime_error("no " + std::string(kProjectFile) + " in " + to_utf8(dir));
        const bool root = open.empty();
        const fs::path key_dir = fs::weakly_canonical(dir);
        if (done.count(key_dir)) return;
        if (!open.insert(key_dir).second)
            throw std::runtime_error("packages depend on each other: " + to_utf8(dir));
        auto fail = [&](const std::string& why) {
            throw std::runtime_error(to_utf8(file) + ": " + why);
        };

        std::string line, name, main, version;
        for (int number = 1; std::getline(in, line); ++number) {
            if (number == 1 && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;
            auto bad = [&](const std::string& why) {
                throw std::runtime_error(to_utf8(file) + ":" + std::to_string(number) + ": " + why);
            };
            const auto equals = line.find('=');
            if (equals == std::string::npos) bad("expected 'key = value'");
            const std::string key = trim(line.substr(0, equals));
            const std::string value = trim(line.substr(equals + 1));
            if (value.empty()) bad("'" + key + "' has no value");
            if (key == "name") {
                if (!good_name(value)) bad("a name has only latin letters, digits, _ and -");
                name = value;
            } else if (key == "version") {
                if (!good_version(value)) bad("a version looks like '1.2.3'");
                version = value;
                if (root) project.version = value;
            } else if (key == "main") {
                main = value;
            } else if (key == "backend") {
                if (value != "c" && value != "llvm" && value != "cranelift")
                    bad("backend is c, llvm or cranelift");
                if (root) project.backend = value;  // a package does not choose it
            } else if (key == "link") {
                if (!good_name(value)) bad("'" + value + "' is not a library name");
                project.libraries.push_back(value);
            } else if (key == "sdk") {
                const fs::path where = (dir / from_utf8(value)).lexically_normal();
                if (!fs::is_directory(where)) bad("no such directory: " + value);
                project.search.push_back(where);
            } else if (key == "depend") {
                const auto [target, rev] = split_rev(value);
                fs::path where;
                if (looks_like_url(target)) {
                    where = fetch_remote(target, rev, bad);
                    project.search.push_back(where);
                    add(where);  // a git revision is not a declared version
                } else {
                    where = (dir / from_utf8(target)).lexically_normal();
                    if (!fs::is_directory(where)) bad("no such directory: " + target);
                    project.search.push_back(where);
                    add(where, rev);
                }
            } else {
                bad("unknown key '" + key + "'");
            }
        }
        if (name.empty()) throw std::runtime_error(to_utf8(file) + ": 'name' is missing");
        if (!expected_version.empty() && version != expected_version)
            fail("depended on as version " + expected_version + ", but its version is " +
                (version.empty() ? "not set" : version));
        if (root) {
            project.name = name;
            project.main = (dir / from_utf8(main.empty() ? "main.dust" : main)).lexically_normal();
        }
        open.erase(key_dir);
        done.insert(key_dir);
    }
};

}  // namespace

Project load_project(const fs::path& dir) {
    Reader reader;
    reader.add(fs::absolute(dir));
    return reader.project;
}

void create_project(const fs::path& dir) {
    const fs::path full = fs::absolute(dir).lexically_normal();
    const fs::path last = full.has_filename() ? full.filename() : full.parent_path().filename();
    const std::string name = to_utf8(last);
    if (!good_name(name))
        throw std::runtime_error("a project name has only latin letters, digits, _ and -");
    const fs::path file = full / kProjectFile, main = full / "main.dust";
    if (fs::exists(file) || fs::exists(main))
        throw std::runtime_error(to_utf8(full) + " already has a project or a main.dust");
    fs::create_directories(full);
    std::ofstream out(file, std::ios::binary);
    out << "name = " << name << "\nversion = 0.1.0\nmain = main.dust\n";
    std::ofstream program(main, std::ios::binary);
    program << "function main():\n    print(\"Hello from " << name << "\")\n";
    out.close();
    program.close();
    if (!out || !program) throw std::runtime_error("cannot write in " + to_utf8(full));
}

}  // namespace dust
