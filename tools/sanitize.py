"""Builds every test program with AddressSanitizer and UBSan and runs it (Linux, clang).

    python3 tools/sanitize.py            # the test programs
    python3 tools/sanitize.py 200 1      # 200 random programs of fuzz_rich.py, seed 1

A report means the compiler produced code that touches memory it must not.
"""
import os
import pathlib
import random
import subprocess
import sys
import tempfile

import fuzz_rich

root = pathlib.Path(__file__).resolve().parent.parent
dustinc = str(root / "build" / "dustinc")
FLAGS = "-fsanitize=address,undefined -fno-sanitize-recover=all -g"


def main():
    with tempfile.TemporaryDirectory() as temporary:
        folder = pathlib.Path(temporary)
        compiler = folder / "cc"
        compiler.write_text(f'#!/bin/sh\nexec clang {FLAGS} "$@"\n')
        compiler.chmod(0o755)
        env = dict(os.environ, DUSTINC_CC=str(compiler))
        sources = sorted([*(root / "tests" / "run").glob("*.dust"),
                          *(root / "tests" / "panics").glob("*.dust"),
                          *(root / "tests" / "projects").glob("*/main.dust"),
                          *(root / "bench").glob("*.dust")])
        expected = {}
        if len(sys.argv) > 1:
            seed = int(sys.argv[2]) if len(sys.argv) > 2 else 1
            sources = []
            for number in range(int(sys.argv[1])):
                text, output = fuzz_rich.program(random.Random(seed * 1000003 + number))
                source = folder / f"random{seed}_{number}.dust"
                source.write_text(text, encoding="utf-8")
                sources.append(source)
                expected[source] = output
        reports, skipped = [], 0
        for source in sources:
            exe = folder / "program"
            built = subprocess.run([dustinc, "build", str(source), "-o", str(exe)], cwd=folder,
                                   env=env, capture_output=True, text=True, timeout=600)
            name = source.relative_to(root).as_posix() if root in source.parents else source.name
            if built.returncode != 0:
                print(f"skipped {name}: {built.stderr.strip().splitlines()[0][:100]}")
                skipped += 1
                if source in expected:
                    reports.append((name, "does not build\n" + built.stderr))
                continue
            # A program that panics stops where it is, so it is not asked to free anything.
            options = "detect_leaks=0" if "panics" in source.parts else "detect_leaks=1"
            r = subprocess.run([str(exe)], capture_output=True, text=True, errors="replace",
                               timeout=600, stdin=subprocess.DEVNULL, cwd=folder,
                               env=dict(os.environ, ASAN_OPTIONS=options))
            if source in expected and (r.returncode != 0 or r.stdout != expected[source]):
                reports.append((name, f"exit {r.returncode} or wrong output\n{r.stderr}"))
            elif "Sanitizer" in r.stderr or "runtime error:" in r.stderr:
                reports.append((name, r.stderr))
        for name, text in reports:
            print(f"--- {name}\n{text[:900]}")
        print(f"{len(sources) - skipped} programs run, {skipped} not built, {len(reports)} reports")
        sys.exit(1 if reports else 0)


if __name__ == "__main__":
    main()
