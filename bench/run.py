"""Compares dustinc, Rust and Python on the same programs (Windows).

    python bench/run.py [runs]

Measures wall time (best of the runs), processor time, peak memory, size of the
program and time to build it.
"""
import ctypes
import ctypes.wintypes as w
import pathlib
import subprocess
import sys
import time

here = pathlib.Path(__file__).resolve().parent
root = here.parent
out = root / "build" / "bench"
dustinc = str(root / "build" / "Release" / "dustinc.exe")
rustc = str(pathlib.Path.home() / ".cargo" / "bin" / "rustc.exe")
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
    for _ in range(runs):
        start = time.perf_counter()
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        output, errors = process.communicate(timeout=900)
        wall = time.perf_counter() - start
        cpu, memory = used(int(process._handle))
        if process.returncode != 0:
            return None, errors.decode(errors="replace")[:400]
        if best is None or wall < best[0]:
            best = (wall, cpu, memory)
    return best, output.decode().strip()


BUILDS = {
    "dust": lambda src, exe: [dustinc, "build", f"{src}.dust", "-o", exe],
    "dust (old gcc)": lambda src, exe: [dustinc, "build", f"{src}.dust", "-o", exe, "--cc", "gcc"],
    "dust (llvm)": lambda src, exe: [dustinc, "build", f"{src}.dust", "-o", exe,
                                     "--backend", "llvm"],
    "rust": lambda src, exe: [rustc, "-C", "opt-level=3", f"{src}.rs", "-o", exe],
}


def main():
    runs = int(sys.argv[1]) if len(sys.argv) > 1 else 3
    out.mkdir(parents=True, exist_ok=True)
    sys.stdout.reconfigure(encoding="utf-8")
    names = ["fib", "sieve", "float", "map", "strings", "objects", "threads"]
    for name in names:
        print(f"\n== {name}")
        print(f"{'':16}{'time s':>8}{'cpu s':>8}{'RAM MB':>8}{'build s':>9}{'exe KB':>8}")
        answers = {}
        rows = [(label, None) for label in BUILDS] + [("python", [])]
        if name == "threads":
            rows.append(("python procs", ["processes"]))
        for label, extra in rows:
            build_time, size = "", ""
            if extra is None:
                exe = out / f"{name}-{len(answers)}.exe"
                start = time.perf_counter()
                r = subprocess.run(BUILDS[label](str(here / name), str(exe)),
                                   capture_output=True, encoding="utf-8", errors="replace")
                if r.returncode != 0:
                    print(f"{label:16}BUILD FAILED\n{r.stderr[:600]}")
                    answers[label] = None
                    continue
                build_time = f"{time.perf_counter() - start:.2f}"
                size = f"{exe.stat().st_size // 1024}"
                command = [str(exe)]
            else:
                command = [python, str(here / f"{name}.py"), *extra]
            result, answer = measure(command, runs)
            answers[label] = answer
            if result is None:
                print(f"{label:16}FAILED: {answer}")
                continue
            wall, cpu, memory = result
            # A pool of processes: only the parent would be counted.
            cpu_text = "-" if extra else f"{cpu:.2f}"
            memory_text = "-" if extra else f"{memory:.0f}"
            print(f"{label:16}{wall:8.2f}{cpu_text:>8}{memory_text:>8}{build_time:>9}{size:>8}")
        same = len(set(answers.values())) == 1
        print("answers agree: " + (str(next(iter(answers.values()))) if same else f"NO {answers}"))


main()
