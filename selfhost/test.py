"""Builds the self-hosted compiler three times over and checks it.

    python selfhost/test.py

stage1  dustc.dust built by the main compiler (C++)
stage2  dustc.dust built by stage1
stage3  dustc.dust built by stage2
The C that stage2 and stage3 write must be the same, byte for byte.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import time

here = pathlib.Path(__file__).resolve().parent
root = here.parent
out = root / "build" / "selfhost"
suffix = ".exe" if os.name == "nt" else ""
dustinc = str(root / "build" / ("Release" if os.name == "nt" else "") / ("dustinc" + suffix))
clang = shutil.which("clang") or "C:/Program Files/LLVM/bin/clang.exe"


def run(command, **options):
    r = subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace",
                       timeout=300, **options)
    return r.returncode, r.stdout, r.stderr


def must(command, **options):
    code, output, errors = run(command, **options)
    if code != 0:
        sys.exit(f"{command[0]} failed ({code}):\n{output}{errors}")
    return output


def translate(compiler, source, name):
    """Runs a stage on a program and builds the C it wrote; returns the program."""
    shutil.copy(source, out / f"{name}.dust")     # plain names: the input is read as bytes
    c = out / f"{name}.c"
    c.unlink(missing_ok=True)
    must([str(compiler)], input=f"{name}.dust\n{name}.c\n", cwd=out)
    exe = out / (name + suffix)
    must([clang, "-O2", "-w", "-D_CRT_SECURE_NO_WARNINGS", str(c), "-o", str(exe)])
    return exe


def main():
    out.mkdir(parents=True, exist_ok=True)
    source = here / "dustc.dust"
    stage1 = out / ("stage1" + suffix)
    must([dustinc, "build", str(source), "-o", str(stage1)])
    start = time.perf_counter()
    stage2 = translate(stage1, source, "stage2")
    stage3 = translate(stage2, source, "stage3")
    translate(stage3, source, "stage4")
    seconds = time.perf_counter() - start
    checks = [("stage2 and stage3 write the same C",
               (out / "stage3.c").read_bytes() == (out / "stage4.c").read_bytes()
               and (out / "stage2.c").read_bytes() == (out / "stage3.c").read_bytes())]
    for program in (here / "sample.dust", here / "moves.dust", here / "methods.dust",
                    here / "generics.dust", here / "classes.dust", here / "floats.dust",
                    here / "lists.dust",
                    root / "tests" / "run" / "traits.dust",
                    here / "closures.dust",
                    here / "threads.dust", here / "channels.dust", here / "process.dust",
                    root / "bench" / "fib.dust", root / "bench" / "sieve.dust",
                    root / "bench" / "strings.dust", root / "bench" / "float.dust"):
        built = translate(stage3, program, "test_" + program.stem)
        mine = run([str(built)])
        theirs = out / ("main_" + program.stem + suffix)
        must([dustinc, "build", str(program), "-o", str(theirs)])
        wanted = run([str(theirs)])
        checks.append((f"{program.name} gives what the main compiler gives", mine == wanted))
        if mine != wanted:
            print(mine, wanted)

    # Modules: a program split across files, resolved beside the main one.
    modules_main = here / "modules" / "main.dust"
    modules_c = out / "test_modules.c"
    modules_c.unlink(missing_ok=True)
    must([str(stage3)], input=f"{modules_main}\n{modules_c}\n")
    modules_exe = out / ("test_modules" + suffix)
    must([clang, "-O2", "-w", "-D_CRT_SECURE_NO_WARNINGS", str(modules_c), "-o", str(modules_exe)])
    mine = run([str(modules_exe)])
    modules_theirs = out / ("main_modules" + suffix)
    must([dustinc, "build", str(modules_main), "-o", str(modules_theirs)])
    wanted = run([str(modules_theirs)])
    checks.append(("modules: a program split across files gives what the main compiler gives",
                   mine == wanted))
    if mine != wanted:
        print(mine, wanted)

    # Two files that import each other must be refused, by both compilers.
    cycle = out / "cycle"
    cycle.mkdir(exist_ok=True)
    (cycle / "a.dust").write_text("import b\nfunction main():\n    pass\n")
    (cycle / "b.dust").write_text("import a\n")
    cycle_main = cycle / "a.dust"
    mine = run([str(stage3)], input=f"{cycle_main}\n{out / 'cycle.c'}\n")
    theirs = run([dustinc, "check", str(cycle_main)])
    checks.append(("modules: an import cycle is refused by both compilers",
                   mine[0] == 1 and theirs[0] == 1
                   and "import each other" in mine[1] + mine[2]
                   and "import each other" in theirs[1] + theirs[2]))
    if not checks[-1][1]:
        print(mine, theirs)
    # Both compilers must refuse every broken program, at the same line.
    refused = 0
    broken = sorted((here / "errors").glob("*.dust"))
    for program in broken:
        shutil.copy(program, out / "broken.dust")
        theirs = run([dustinc, "check", "broken.dust"], cwd=out)
        mine = run([str(stage3)], input="broken.dust\nbroken.c\n", cwd=out)
        line = re.search(r"broken\.dust:(\d+)", theirs[2])
        found = re.search(r"broken\.dust:(\d+): error", mine[1])
        if theirs[0] == 1 and mine[0] == 1 and line and found and line[1] == found[1]:
            refused += 1
        else:
            print(f"  {program.name}: main {theirs[0]} {theirs[2][:150]!r}\n"
                  f"  {program.name}: self {mine[0]} {mine[1][:150]!r}")
    checks.append((f"{refused} of {len(broken)} mistakes found on the same line",
                   refused == len(broken)))
    # The self-hosted CLI (selfhost/driver.dust): built once by the main
    # compiler, it must then rebuild itself with itself (no C++ involved the
    # second time) and both generations must build an ordinary program to
    # the same result as the main compiler.
    driver_source = here / "driver.dust"
    driver1 = out / ("dustinc-self1" + suffix)
    must([dustinc, "build", str(driver_source), "-o", str(driver1)])
    sample_by_driver = out / ("sample_by_driver1" + suffix)
    must([str(driver1), "build", str(here / "sample.dust"), "-o", str(sample_by_driver)])
    sample_by_main = out / ("sample_by_main" + suffix)
    must([dustinc, "build", str(here / "sample.dust"), "-o", str(sample_by_main)])
    checks.append(("driver.dust (built by main): sample.dust gives what the main compiler gives",
                   run([str(sample_by_driver)]) == run([str(sample_by_main)])))
    driver_c1 = here / ".driver.dustinc-self.c"
    driver_c1.unlink(missing_ok=True)
    must([str(driver1), "build", str(driver_source), "-o", str(out / ("dustinc-self2" + suffix))])
    generation1_c = driver_c1.read_bytes()
    driver2 = out / ("dustinc-self2" + suffix)
    sample_by_driver2 = out / ("sample_by_driver2" + suffix)
    must([str(driver2), "build", str(here / "sample.dust"), "-o", str(sample_by_driver2)])
    checks.append(("driver.dust (rebuilt by itself) still gives what the main compiler gives",
                   run([str(sample_by_driver2)]) == run([str(sample_by_main)])))
    must([str(driver2), "build", str(driver_source), "-o", str(out / ("dustinc-self3" + suffix))])
    generation2_c = driver_c1.read_bytes()
    checks.append(("driver.dust rebuilding itself twice writes the same C",
                   generation1_c == generation2_c))
    driver_c1.unlink(missing_ok=True)

    for name, ok in checks:
        print(("ok   " if ok else "FAIL ") + name)
    lines = len(source.read_text(encoding="utf-8").splitlines())
    print(f"dustc.dust: {lines} lines; three self-builds took {seconds:.1f} s")
    sys.exit(0 if all(ok for _, ok in checks) else 1)


if __name__ == "__main__":
    main()
