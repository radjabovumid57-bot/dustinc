cmake_minimum_required(VERSION 3.20)
project(dustinc VERSION 0.30.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(dustinc
    src/main.cpp
    src/loader.cpp
    src/project.cpp
    src/run_process.cpp
    src/lexer.cpp
    src/parser.cpp
    src/checker.cpp
    src/codegen_c.cpp
    src/codegen_llvm.cpp
    src/codegen_clif.cpp
    src/clone.cpp
    src/mir_lower.cpp
    src/mir_verify.cpp
    src/mir_print.cpp
    src/mir_borrow.cpp
    src/mir_threads.cpp
)

# Checks that the MIR verifier rejects broken input.
add_executable(mir_verify_test tests/mir_verify_test.cpp src/mir_verify.cpp)
target_include_directories(mir_verify_test PRIVATE src)

if(MSVC)
    target_compile_options(dustinc PRIVATE /W4 /utf-8 /permissive-)
    target_compile_definitions(dustinc PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(dustinc PRIVATE -Wall -Wextra)
endif()
