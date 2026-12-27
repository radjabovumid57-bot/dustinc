"""Compares Python, C, C++, Rust and dustinc on the same programs (Windows).

    python bench/run_all.py [runs]

Measures wall time (best of the runs), processor time, peak memory, size of the
program and time to build it. The C and C++ compilers and rustc can be chosen
with BENCH_CC, BENCH_CXX and BENCH_RUSTC; the dust compiler with DUSTINC.
"""
import ctypes
import ctypes.wintypes as w
import json
import os
import pathlib
import shutil
import subprocess
import sys
import time

here = pathlib.Path(__file__).resolve().parent
root = here.parent
out = root / "build" / "bench-all"
dustinc = os.environ.get("DUSTINC", str(root / "build" / "Release" / "dustinc.exe"))
cc = os.environ.get("BENCH_CC") or shutil.which("gcc") or "gcc"
cxx = os.environ.get("BENCH_CXX") or shutil.which("g++") or "g++"
rustc = (os.environ.get("BENCH_RUSTC") or shutil.which("rustc")
         or str(pathlib.Path.home() / ".cargo" / "bin" / "rustc.exe"))
# rustc's Windows GNU target looks for x86_64-w64-mingw32-gcc; w64devkit ships gcc.exe.
rust_linker = os.environ.get("BENCH_RUST_LINKER")
# The real interpreter: a virtual environment's python.exe only starts another one.
python = getattr(sys, "_base_executable", sys.executable)

kernel = ctypes.WinDLL("kernel32", use_last_error=True)


class Memory(ctypes.Structure):
    _fields_ = [("cb", w.DWORD), ("faults", w.DWORD)] + [
        (name, ctypes.c_size_t) for name in ("peak_working", "working", "a", "b", "c", "d",
                                             "pagefile", "peak_pagefile")]


def used(handle):
    """(processor seconds, peak memory in MB) of a process that has ended."""
    times = [w.FILETIME() for _ in range(4)]
    kernel.GetProcessTimes(w.HANDLE(handle), *[ctypes.byref(t) for t in times])
    cpu = sum((t.dwHighDateTime << 32 | t.dwLowDateTime) for t in times[2:]) / 1e7
    memory = Memory(cb=ctypes.sizeof(Memory))
    kernel.K32GetProcessMemoryInfo(w.HANDLE(handle), ctypes.byref(memory), memory.cb)
    return cpu, memory.peak_working / 1048576


def measure(command, runs):
    best = None
    samples = []
    for _ in range(runs):
        start = time.perf_counter()
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        output, errors = process.communicate(timeout=900)
        wall = time.perf_counter() - start
        cpu, memory = used(int(process._handle))
        if process.returncode != 0:
            return None, errors.decode(errors="replace")[:400], samples
        samples.append({"wall": wall, "cpu": cpu, "ram_mb": memory})
        if best is None or wall < best[0]:
            best = (wall, cpu, memory)
    return best, output.decode().strip(), samples


BUILDS = [
    ("C", lambda src, exe: [cc, "-O3", "-std=c11", f"{src}.c", "-o", exe]),
    ("C++", lambda src, exe: [cxx, "-O3", "-std=c++17", "-pthread", f"{src}.cpp", "-o", exe]),
    ("Rust", lambda src, exe: [rustc, "-C", "opt-level=3"]
     + (["-C", f"linker={rust_linker}"] if rust_linker else []) + [f"{src}.rs", "-o", exe]),
    ("dust", lambda src, exe: [dustinc, "build", f"{src}.dust", "-o", exe, "--cc", cc]),
    ("Python", None),
]


def main():
    runs = int(sys.argv[1]) if len(sys.argv) > 1 else 3
    out.mkdir(parents=True, exist_ok=True)
    sys.stdout.reconfigure(encoding="utf-8")
    names = ["fib", "sieve", "float", "map", "strings", "objects", "threads"]
    results = {"runs": runs, "tools": {"python": python, "gcc": cc, "g++": cxx,
                                       "rustc": rustc, "dustinc": dustinc}, "benchmarks": {}}
    for name in names:
        print(f"\n== {name}")
        print(f"{'':18}{'time s':>8}{'cpu s':>8}{'RAM MB':>8}{'build s':>9}{'exe KB':>8}")
        answers = {}
        rows = [(label, None) for label, _ in BUILDS if label != "Python"] + [("Python", [])]
        if name == "threads":
            rows.append(("Python (procs)", ["processes"]))
        bench = {}
        for number, (label, extra) in enumerate(rows):
            build_time = size = None
            if label.startswith("Python"):
                command = [python, str(here / f"{name}.py"), *extra]
            elif extra is None:
                build = dict(BUILDS)[label]
                exe = out / f"{name}-{number}.exe"
                start = time.perf_counter()
                r = subprocess.run(build(str(here / name), str(exe)),
                                   capture_output=True, encoding="utf-8", errors="replace")
                if r.returncode != 0:
                    print(f"{label:18}BUILD FAILED\n{r.stderr[:600]}")
                    answers[label] = None
                    bench[label] = {"error": r.stderr[:600]}
                    continue
                build_time = time.perf_counter() - start
                size = exe.stat().st_size
                command = [str(exe)]
            else:
                raise AssertionError(label)
            result, answer, samples = measure(command, runs)
            answers[label] = answer
            if result is None:
                print(f"{label:18}FAILED: {answer}")
                bench[label] = {"error": answer}
                continue
            wall, cpu, memory = result
            # A pool of processes: only the parent would be counted.
            cpu_text = "-" if extra else f"{cpu:.2f}"
            memory_text = "-" if extra else f"{memory:.0f}"
            build_text = "" if build_time is None else f"{build_time:.2f}"
            size_text = "" if size is None else f"{size // 1024}"
            print(f"{label:18}{wall:8.2f}{cpu_text:>8}{memory_text:>8}{build_text:>9}{size_text:>8}")
            bench[label] = {"wall_s": wall, "cpu_s": cpu, "ram_mb": memory,
                            "build_s": build_time, "exe_bytes": size,
                            "answer": answer, "samples": samples}
        same = len(set(answers.values())) == 1
        print("answers agree: " + (str(next(iter(answers.values()))) if same else f"NO {answers}"))
        results["benchmarks"][name] = {"agree": same, "answers": answers, "rows": bench}
    results_path = out / "results.json"
    results_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nsaved: {results_path}")


if __name__ == "__main__":
    main()
