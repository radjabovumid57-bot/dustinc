// dustinc: compiler driver. Translates .dust to C and hands it to a C compiler.
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "checker.hpp"
#include "codegen_c.hpp"
#include "codegen_clif.hpp"
#include "codegen_llvm.hpp"
#include "loader.hpp"
#include "mir_passes.hpp"
#include "project.hpp"
#include "run_process.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

using dust::Arg;
using dust::run_process;

int usage() {
    std::cerr << "dustinc 0.30\n"
                 "  dustinc new    <directory>\n"
                 "  Without a file, or with a directory, the commands below use\n"
                 "  dustinc.project found there.\n"
                 "  dustinc check  <file.dust>\n"
                 "  dustinc emit-c <file.dust> [-o out.c]\n"
                 "  dustinc emit-mir <file.dust> [-o out.mir]\n"
                 "  dustinc emit-llvm <file.dust> [-o out.ll]\n"
                 "  dustinc emit-clif <file.dust> [-o out.clif]\n"
                 "  dustinc build  <file.dust> [-o program] [--cc gcc|clang] [--link lib]...\n"
                 "  dustinc run    <file.dust> [--cc gcc|clang] [--link lib]...\n"
                 "  --backend c|llvm|cranelift (build, run): default c; llvm needs clang,\n"
                 "                 cranelift needs clang and the dustinc-clif tool\n"
                 "  --debug (emit-c, build, run): no optimization, lines and variables of the\n"
                 "                 .dust source for gdb; C backend only\n"
                 "  --heap (with --freestanding): the program supplies dust_heap_resize and\n"
                 "    dust_heap_free, so strings and lists work\n"
                 "  --tasks (with --heap): the program supplies a scheduler, so spawn and\n"
                 "    channels work\n"
                 "  --freestanding (emit-c, build, check): no OS and no C library; build\n"
                 "                 makes an object file that you link yourself\n"
                 "  --sdk <dir>: also look for imported modules there\n"
                 "  --unsaved <copy> (check): read the file's text from <copy>; for editors\n"
                 "  --target <triple> (build): for another system, with --cc clang; for example\n"
                 "                 aarch64-linux-android24 with the clang of the Android NDK\n"
                 "The C compiler can also be set with the DUSTINC_CC environment variable.\n";
    return 2;
}

void write_file(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
    out.close();
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

void report(const std::vector<dust::SourceFile>& files, const dust::CompileError& e,
            bool full_paths = false) {
    const dust::SourceFile& file = files[static_cast<std::size_t>(e.loc.file)];
    std::cerr << (full_paths ? file.path : file.name) << ':' << e.loc.line << ':' << e.loc.col << ": error: " << e.message
              << '\n';
    std::istringstream lines(file.text);
    std::string line;
    for (int i = 0; i < e.loc.line && std::getline(lines, line); ++i) {}
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty())
        std::cerr << "    " << line << '\n' << std::string(3 + e.loc.col, ' ') << "^\n";
}

// Printing needs an operating system and lists need a heap.
void require_freestanding(const dust::mir::Program& code, bool heap, bool tasks) {
    for (const auto& f : code.functions) {
        for (const auto& block : f.blocks)
            for (const auto& i : block.code) {
                if (!tasks && i.kind == dust::mir::Instruction::Spawn)
                    dust::fail(i.loc, "threads need an operating system, which --freestanding "
                                      "does not have");
                if (!tasks && i.kind == dust::mir::Instruction::Assign &&
                    i.value.kind == dust::mir::Rvalue::Channel)
                    dust::fail(i.loc, "channels need an operating system, which --freestanding "
                                      "does not have");
                if (i.kind == dust::mir::Instruction::Print)
                    dust::fail(i.loc, "print is not available with --freestanding");
                if (i.kind == dust::mir::Instruction::Assign &&
                    i.value.kind == dust::mir::Rvalue::Builtin && i.value.op != "hash_str" &&
                    i.value.op != "hash_int" && i.value.op != "byte" && i.value.op != "find" &&
                    !(heap && (i.value.op == "slice" || i.value.op == "chr")))
                    dust::fail(i.loc, "this needs an operating system or a heap, which "
                                      "--freestanding does not have");
                if (heap && i.kind == dust::mir::Instruction::Assign &&
                    i.value.kind == dust::mir::Rvalue::Text &&
                    i.value.args[0].type->kind == dust::TypeKind::Float)
                    dust::fail(i.loc, "a float cannot be turned into text with --freestanding");
                if (!heap && i.kind == dust::mir::Instruction::Assign &&
                    i.value.kind == dust::mir::Rvalue::Closure && !i.value.args.empty())
                    dust::fail(i.loc, "a closure that captures variables needs a heap, which "
                                      "--freestanding does not have");
                if (!heap && i.kind == dust::mir::Instruction::Assign &&
                    (i.value.kind == dust::mir::Rvalue::Concat ||
                     i.value.kind == dust::mir::Rvalue::Text))
                    dust::fail(i.loc, "building strings needs a heap, which --freestanding "
                                      "does not have");
            }
        for (const auto& local : f.locals)
            if (!heap && local.type->owns && !local.type->copies)
                throw std::runtime_error(f.source + ": List<T> needs a heap, which "
                                                    "--freestanding does not have");
    }
}

// The directory that holds std/, found by walking up from the compiler itself.
fs::path library_root() {
    fs::path self;
#ifdef _WIN32
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, 32768);
    self.assign(buffer, buffer + length);
#else
    std::error_code error;
    self = fs::read_symlink("/proc/self/exe", error);
#endif
    for (fs::path dir = self.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        if (fs::exists(dir / "std" / "core.dust")) return dir;
        if (dir == dir.parent_path()) break;
    }
    return {};
}

int drive(const std::vector<Arg>& args) {
    if (args.empty()) return usage();
    const std::string command = fs::path(args[0]).string();
    if (command == "new") {
        if (args.size() != 2) return usage();
        dust::create_project(args[1]);
        return 0;
    }
    if (command != "check" && command != "emit-c" && command != "emit-mir" &&
        command != "emit-llvm" && command != "emit-clif" && command != "build" && command != "run")
        return usage();

    // A file, or a project: a directory, by default the current one.
    const bool named = args.size() > 1 && args[1][0] != '-';
    const bool is_project = !named || fs::is_directory(args[1]);
    dust::Project project;
    if (is_project) project = dust::load_project(named ? fs::path(args[1]) : fs::current_path());
    const fs::path input = is_project ? project.main : fs::path(args[1]);
    fs::path output;
    fs::path cc;
    std::vector<Arg> libraries;
    bool freestanding = false;
    bool heap = false;
    bool tasks = false;
    fs::path unsaved;  // an editor's copy of the file being checked
    std::string target;  // empty: the machine the compiler runs on
    bool debug = false;
    std::string backend = project.backend.empty() ? "c" : project.backend;
    std::vector<fs::path> search = project.search;
    for (const auto& name : project.libraries)
        libraries.push_back(fs::path("-l" + name).native());
    for (std::size_t i = named ? 2 : 1; i < args.size(); ++i) {
        const std::string option = fs::path(args[i]).string();
        if (option == "--freestanding") {
            freestanding = true;
            continue;
        }
        if (option == "--heap") {
            heap = true;
            continue;
        }
        if (option == "--tasks") {
            tasks = true;
            continue;
        }
        if (option == "--debug") {
            debug = true;
            continue;
        }
        if (i + 1 >= args.size()) return usage();
        if (option == "-o") output = args[++i];
        else if (option == "--cc") cc = args[++i];
        else if (option == "--backend") backend = fs::path(args[++i]).string();
        else if (option == "--sdk") search.emplace_back(args[++i]);
        else if (option == "--unsaved") unsaved = args[++i];
        else if (option == "--target") target = fs::path(args[++i]).string();
        else if (option == "--link") libraries.push_back(fs::path("-l").native() + args[++i]);
        else return usage();
    }
    if (heap && !freestanding) return usage();
    // A program for another system is built here but cannot be run here.
    if (!target.empty() && (command != "build" || freestanding)) return usage();
    if (!target.empty() && backend == "cranelift")
        throw std::runtime_error("the Cranelift backend cannot build for another system");
    if (!unsaved.empty() && (command != "check" || is_project)) return usage();
    if (tasks && !heap) return usage();
    if (freestanding && (command == "run" || !libraries.empty())) return usage();
    if (backend != "c" && backend != "llvm" && backend != "cranelift") return usage();
    if (command == "emit-llvm") backend = "llvm";
    if (command == "emit-clif") backend = "cranelift";
    const bool llvm = backend == "llvm", cranelift = backend == "cranelift";
    if ((llvm || cranelift) && (freestanding || command == "emit-c"))
        throw std::runtime_error("only the C backend does emit-c and --freestanding");
    // A project may name another backend; --debug needs the C one.
    if (debug && (llvm || cranelift))
        throw std::runtime_error("--debug works only with the C backend (--backend c)");
    if (cc.empty()) {
        const char* env = std::getenv("DUSTINC_CC");
        cc = env && *env ? env : llvm || cranelift || !target.empty() ? "clang" : "gcc";
#ifdef _WIN32
        // The LLVM installer does not add itself to PATH.
        const fs::path installed = "C:/Program Files/LLVM/bin/clang.exe";
        wchar_t found[32768];
        // clang builds faster programs than an old gcc, so it is taken when it is
        // there. --debug (gdb) and --freestanding stay with gcc.
        const bool have = SearchPathW(nullptr, L"clang.exe", nullptr, 32768, found, nullptr);
        if (!(env && *env) && cc == "gcc" && !debug && !freestanding &&
            (have || fs::exists(installed)))
            cc = "clang";
        if (cc == "clang" && !have && fs::exists(installed)) cc = installed;
#endif
    }

    // An editor checks one file, so find what its project or this installation adds.
    if (!unsaved.empty()) {
        for (fs::path dir = fs::absolute(input).parent_path(); !dir.empty(); dir = dir.parent_path()) {
            if (fs::exists(dir / dust::kProjectFile)) {
                for (const fs::path& found : dust::load_project(dir).search)
                    search.push_back(found);
                break;
            }
            if (dir == dir.parent_path()) break;
        }
        std::error_code missing;
        if (const fs::path root = library_root(); !root.empty())
            for (const auto& sdk : fs::directory_iterator(root / "sdk", missing))
                if (sdk.is_directory()) search.push_back(sdk.path());
    }

    const std::vector<fs::path> sdks = search;
    if (const fs::path root = library_root(); !root.empty()) search.push_back(root);

    std::string c_code, ir;  // ir: LLVM or Cranelift text
    std::vector<dust::SourceFile> files;
    std::vector<std::string> headers;  // of extern blocks
    try {
        dust::Program program = dust::load(input, files, search, unsaved);
        dust::check(program);
        for (const auto& m : program.modules)
            for (const auto& e : m.externs)
                if (!e.header.empty()) headers.push_back(e.header);
        std::vector<std::string> names;
        for (const auto& f : files) names.push_back(f.name);
        const dust::mir::Program code = dust::mir::lower(program);
        for (const auto& f : code.functions) {
            const std::string broken = dust::mir::verify(f);
            if (!broken.empty())
                throw std::runtime_error("internal compiler error: invalid MIR in " + broken);
        }
        dust::CompileErrors borrows;
        for (const auto& f : code.functions) {
            try {
                dust::mir::borrow_check(f);
            } catch (const dust::CompileError& e) {
                if (borrows.list.size() < dust::kMaxErrors) borrows.list.push_back(e);
            }
        }
        if (!borrows.list.empty()) throw borrows;
        dust::mir::check_threads(program, code);
        if (freestanding) require_freestanding(code, heap, tasks);
        if (command == "check") return 0;
        if (command == "emit-mir") {
            const std::string text = dust::mir::print(code);
            if (output.empty()) {
                std::cout << text;
            } else {
                if (fs::exists(output) && fs::equivalent(input, output))
                    throw std::runtime_error("output would overwrite the source file");
                write_file(output, text);
            }
            return 0;
        }
        if (llvm || cranelift)
            for (const auto& f : code.functions)
                for (const auto& block : f.blocks)
                    for (const auto& i : block.code)
                        if (i.kind == dust::mir::Instruction::Assign &&
                            i.value.kind == dust::mir::Rvalue::Builtin &&
                            i.value.op == "run_process")
                            dust::fail(i.loc, "run_process() works only with the C backend "
                                              "(--backend c)");
        if (llvm) {
            dust::LlvmOutput out = dust::emit_llvm(program, code, names);
            ir = std::move(out.ir);
            c_code = std::move(out.support);
        } else if (cranelift) {
#ifdef _WIN32
            dust::ClifOutput out = dust::emit_clif(program, code, names, true);
#else
            dust::ClifOutput out = dust::emit_clif(program, code, names, false);
#endif
            ir = std::move(out.clif);
            c_code = std::move(out.support);
        } else {
            std::vector<std::string> paths;
            if (debug)
                for (const auto& f : files) paths.push_back(f.path);
            c_code = dust::emit_c(program, code, names, freestanding, paths, heap);
        }
    } catch (const dust::CompileError& e) {
        report(files, e, !unsaved.empty());
        return 1;
    } catch (const dust::CompileErrors& all) {
        for (const dust::CompileError& e : all.list) report(files, e, !unsaved.empty());
        if (all.list.size() >= dust::kMaxErrors)
            std::cerr << "stopped after " << all.list.size() << " errors\n";
        else if (all.list.size() > 1)
            std::cerr << all.list.size() << " errors\n";
        return 1;
    }

    // A project's results go to its build directory.
    fs::path stem = input;
    if (is_project) {
        stem = input.parent_path() / "build" / project.name;
        if (output.empty()) fs::create_directories(stem.parent_path());
        stem += ".dust";  // replaced below by the right extension
    }

    if (command == "emit-c" || command == "emit-llvm" || command == "emit-clif") {
        const bool c = command == "emit-c";
        if (output.empty())
            output = stem.replace_extension(c ? ".c" : llvm ? ".ll" : ".clif");
        if (fs::exists(output) && fs::equivalent(input, output))
            throw std::runtime_error("output would overwrite the source file");
        write_file(output, c ? c_code : ir);
        return 0;
    }

#ifdef _WIN32
    const bool windows = target.empty() || target.find("windows") != std::string::npos;
#else
    const bool windows = target.find("windows") != std::string::npos;
#endif
    const char* extension = windows ? ".exe" : "";
    if (freestanding) extension = ".o";
    if (output.empty()) output = stem.replace_extension(extension);
    output = fs::absolute(output);
    if (fs::exists(output) && fs::equivalent(input, output))
        throw std::runtime_error("output would overwrite the source file");

    // Intermediate C lives in its own directory, so no user file gets overwritten.
    // The C compiler runs inside it and sees only plain ASCII relative names.
    const fs::path work = output.parent_path() / ".dustinc-build";
    fs::create_directories(work);
    write_file(work / "out.c", c_code);
    std::vector<Arg> compile = {cc.native(),
                                      fs::path("-std=c99").native(),
                                      fs::path("-O2").native(),
                                      fs::path("-fwrapv").native(),
                                      // Ptr(address) may look at memory as any type.
                                      fs::path("-fno-strict-aliasing").native(),
                                      // else clang on Windows warns about fopen
                                      fs::path("-D_CRT_SECURE_NO_WARNINGS").native(),
                                      fs::path("out.c").native(),
                                      fs::path("-o").native(),
                                      fs::path(std::string("out") + extension).native()};
    if (llvm) {
        // Link-time optimization lets the runtime helpers be inlined.
        write_file(work / "out.ll", ir);
        compile = {cc.native()};
        for (const char* option : {"-O2", "-fwrapv", "-fno-strict-aliasing",
                                   "-D_CRT_SECURE_NO_WARNINGS", "-Wno-override-module", "out.ll",
                                   "out.c", "-o"})
            compile.push_back(fs::path(option).native());
        // Elsewhere link-time optimization needs lld, which may not be installed.
        if (windows)
            compile.insert(compile.begin() + 1,
                           {fs::path("-flto").native(), fs::path("-fuse-ld=lld").native()});
        compile.push_back(fs::path(std::string("out") + extension).native());
    }
    if (cranelift) {
#ifdef _WIN32
        const char* tool_name = "dustinc-clif.exe";
#else
        const char* tool_name = "dustinc-clif";
#endif
        const char* env = std::getenv("DUSTINC_CLIF");
        const fs::path tool = env && *env ? fs::path(env)
                                          : library_root() / "backend" / "cranelift" / "target" /
                                                "release" / tool_name;
        if (!fs::exists(tool))
            throw std::runtime_error("the Cranelift tool is not built: run 'cargo build "
                                     "--release' in backend/cranelift (looked for " +
                                     tool.string() + ")");
        write_file(work / "out.clif", ir);
        if (run_process({tool.native(), fs::path("out.clif").native(),
                         fs::path("clif.obj").native()},
                        work) != 0) {
            std::cerr << "error: Cranelift failed, see " << (work / "out.clif").string() << '\n';
            return 1;
        }
        compile.insert(compile.end() - 2, fs::path("clif.obj").native());
        compile.insert(compile.begin() + 1, fs::path("-D_CRT_SECURE_NO_WARNINGS").native());
    }
    if (debug)
        for (auto& option : compile)
            if (option == fs::path("-O2").native()) {
                option = fs::path("-O0").native();
                compile.insert(compile.begin() + 1, fs::path("-g").native());
                break;
            }
    // An --sdk directory can hold headers, and next to a header the C file that
    // implements it (name.c) with the libraries that file needs (name.libs).
    // The standard library's own C files are found the same way.
    std::vector<fs::path> with_c = sdks;
    if (const fs::path root = library_root(); !root.empty()) with_c.push_back(root / "std");
    std::set<fs::path> sources;
    for (const fs::path& sdk : with_c) {
        const fs::path dir = fs::absolute(sdk);
        compile.insert(compile.end() - 2, fs::path("-I").native() + dir.native());
        for (const std::string& header : headers) {
            fs::path part = dir / header;
            if (!fs::exists(part.replace_extension(".c")) || !sources.insert(part).second) continue;
            compile.insert(compile.end() - 2, part.native());
            // .libs names the Windows libraries a C file needs.
            if (!windows) continue;
            std::ifstream libs(part.replace_extension(".libs"));
            for (std::string name; libs >> name;)
                libraries.push_back(fs::path("-l" + name).native());
        }
    }
    compile.insert(compile.end(), libraries.begin(), libraries.end());
    // Unix keeps the mathematical functions and threads in libraries of their own.
    if (!freestanding && !windows) {
        compile.push_back(fs::path("-pthread").native());
        compile.push_back(fs::path("-lm").native());
    }
    if (!target.empty()) compile.insert(compile.begin() + 1, fs::path("--target=" + target).native());
    if (freestanding) {
        compile.insert(compile.begin() + 1, {fs::path("-ffreestanding").native(),
                                             fs::path("-c").native()});
    }
    int code = run_process(compile, work);
    if (code != 0) {
        std::cerr << (code == -1 ? "error: cannot start the C compiler '" + cc.string() + "'\n"
                                 : "error: the C compiler failed, see " +
                                       (work / "out.c").string() + "\n");
        return 1;
    }
    fs::copy_file(work / (std::string("out") + extension), output,
                  fs::copy_options::overwrite_existing);
    fs::remove_all(work);
    if (command == "build") return 0;
    std::cout.flush();
    return run_process({output.native()}, {});
}

int safe_drive(const std::vector<Arg>& args) {
    try {
        return drive(args);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return safe_drive({argv + 1, argv + argc}); }
#else
int main(int argc, char** argv) { return safe_drive({argv + 1, argv + argc}); }
#endif
