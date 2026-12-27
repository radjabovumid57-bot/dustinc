"""Usage: python tests/run_tests.py [path/to/dustinc] [C compiler]"""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parent
EXE = ".exe" if os.name == "nt" else ""
default = root.parent / "build" / ("Release" if os.name == "nt" else "") / ("dustinc" + EXE)
dustinc = str(pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else default)
cc = ["--cc", sys.argv[2]] if len(sys.argv) > 2 else []
os.environ["DUST_LEAK_CHECK"] = "1"  # programs exit with 102 if they leak
clang = shutil.which("clang") or "C:/Program Files/LLVM/bin/clang.exe"
# Programs that run are built by every backend this machine has.
backends = {"c": cc}
if os.path.exists(clang):
    backends["llvm"] = ["--backend", "llvm"]
    if (root.parent / "backend" / "cranelift" / "target" / "release" / ("dustinc-clif" + EXE)).exists():
        backends["cranelift"] = ["--backend", "cranelift"]
    else:
        print("dustinc-clif not built: the Cranelift backend is NOT tested")
else:
    print("clang not found: the LLVM and Cranelift backends are NOT tested")
failed = []
total = 0


def check(source, ok, detail, backend=""):
    global total
    total += 1
    if not ok:
        failed.append(source.name)
        print(f"FAIL {source.parent.name}/{source.name} {backend}\n{detail}")


def invoke(*args):
    return subprocess.run([dustinc, *args], capture_output=True, encoding="utf-8",
                          errors="replace", timeout=120)


with tempfile.TemporaryDirectory() as tmp:
    exe = str(pathlib.Path(tmp) / "program.exe")
    for backend, options in backends.items():
        for source in sorted((root / "run").glob("*.dust")):
            r = invoke("build", str(source), "-o", exe, *options)
            if r.returncode == 0:
                r = subprocess.run([exe], capture_output=True, encoding="utf-8", timeout=60,
                                   cwd=tmp)
            expected = source.with_suffix(".out").read_text(encoding="utf-8")
            check(source, r.returncode == 0 and r.stdout == expected,
                  f"exit {r.returncode}\n{r.stdout}{r.stderr}", backend)
    for source in sorted((root / "errors").glob("*.dust")):
        message = source.read_text(encoding="utf-8").splitlines()[0][2:]
        r = invoke("check", str(source))
        check(source, r.returncode == 1 and message in r.stderr,
              f"exit {r.returncode}, wanted: {message}\n{r.stderr}")
    for source in sorted((root / "panics").glob("*.dust")):
        message = source.read_text(encoding="utf-8").splitlines()[0][2:]
        for backend, options in backends.items():
            r = invoke("build", str(source), "-o", exe, *options)
            if r.returncode == 0:
                r = subprocess.run([exe], capture_output=True, encoding="utf-8", timeout=60)
            check(source, r.returncode == 101 and message in r.stderr,
                  f"exit {r.returncode}, wanted: {message}\n{r.stderr}", backend)

    # The MIR verifier must reject broken input.
    unit = pathlib.Path(dustinc).with_name("mir_verify_test" + EXE)
    r = subprocess.run([str(unit)], capture_output=True, encoding="utf-8", timeout=60)
    check(unit, r.returncode == 0, r.stderr)

    # Freestanding: build an object, link it with a harness that plays the part
    # of the firmware, and check that the program needs nothing else.
    compiler = sys.argv[2] if len(sys.argv) > 2 else "gcc"
    for source in sorted((root / "freestanding").glob("*.dust")):
        obj = str(pathlib.Path(tmp) / "kernel.o")
        r = invoke("build", str(source), "--freestanding", "-o", obj, *cc)
        if r.returncode == 0:
            r = subprocess.run([compiler, "-std=c99", str(source.with_suffix(".c")), obj,
                                "-o", exe], capture_output=True, encoding="utf-8", timeout=120)
        if r.returncode == 0:
            r = subprocess.run([exe], capture_output=True, encoding="utf-8", timeout=60)
        expected = source.with_suffix(".out").read_text(encoding="utf-8")
        check(source, r.returncode == 0 and r.stdout == expected,
              f"exit {r.returncode}\n{r.stdout}{r.stderr}")

    # Programs that read their input.
    for source in sorted((root / "input").glob("*.dust")):
        for backend, options in backends.items():
            r = invoke("build", str(source), "-o", exe, *options)
            if r.returncode == 0:
                r = subprocess.run([exe], input=source.with_suffix(".in").read_text(encoding="utf-8"),
                                   capture_output=True, encoding="utf-8", timeout=60)
            expected = source.with_suffix(".out").read_text(encoding="utf-8")
            check(source, r.returncode == 0 and r.stdout == expected,
                  f"exit {r.returncode}\n{r.stdout}{r.stderr}", backend)

    # The game's rules need no window; drawing needs Windows with OpenGL 3.3.
    project = root.parent
    programs = [(root / "gfx" / "game.dust", project / "examples" / "game")]
    if os.name == "nt":
        programs.append((root / "gfx" / "pixels.dust", project / "sdk" / "gfx"))
        programs.append((root / "gfx" / "media.dust", project / "sdk" / "gfx"))
        programs.append((root / "gfx" / "scene.dust", project / "sdk" / "gfx"))
        for asset in ("colors.png", "beep.wav", "pyramid.obj"):
            shutil.copy(root / "gfx" / asset, tmp)
    for source, sdk in programs:
        for backend, options in backends.items():
            r = invoke("build", str(source), "-o", exe, "--sdk", str(sdk), *options)
            if r.returncode == 0:
                r = subprocess.run([exe], cwd=tmp, capture_output=True, encoding="utf-8",
                                   timeout=60)
            expected = source.with_suffix(".out").read_text(encoding="utf-8")
            check(source, r.returncode == 0 and r.stdout == expected,
                  f"exit {r.returncode}\n{r.stdout}{r.stderr}", backend)
    if os.name == "nt":
        r = invoke("check", str(project / "examples" / "game" / "fireflies.dust"),
                   "--sdk", str(project / "sdk" / "gfx"))
        check(project / "examples" / "game" / "fireflies.dust", r.returncode == 0, r.stderr)

    # Projects: copied first, because building writes into them.
    projects = pathlib.Path(tmp) / "projects"
    shutil.copytree(root / "project", projects)
    r = invoke("run", str(projects / "app"))
    check(root / "project" / "app" / "main.dust", r.returncode == 0 and r.stdout == "12\n",
          f"exit {r.returncode}\n{r.stdout}{r.stderr}")
    r = invoke("new", str(projects / "fresh"))
    if r.returncode == 0:
        r = subprocess.run([dustinc, "run"], cwd=projects / "fresh", capture_output=True,
                           encoding="utf-8", timeout=120)
    check(root / "project" / "new", r.returncode == 0 and r.stdout == "Hello from fresh\n",
          f"exit {r.returncode}\n{r.stdout}{r.stderr}")
    r = invoke("new", str(projects / "fresh"))
    check(root / "project" / "new-twice", r.returncode == 1 and "already has" in r.stderr, r.stderr)
    (projects / "base" / "dustinc.project").write_text("name = base\ndepend = ../app\n")
    r = invoke("check", str(projects / "app"))
    check(root / "project" / "cycle", r.returncode == 1 and "depend on each other" in r.stderr,
          r.stderr)
    (projects / "base" / "dustinc.project").write_text("name = base\ncolour = red\n")
    r = invoke("check", str(projects / "app"))
    check(root / "project" / "unknown-key", r.returncode == 1 and "unknown key" in r.stderr,
          r.stderr)

    # Versions: a local dependency can pin the package it depends on.
    verdir = pathlib.Path(tmp) / "ver"
    (verdir / "base").mkdir(parents=True)
    (verdir / "app").mkdir(parents=True)
    (verdir / "base" / "dustinc.project").write_text("name = base\nversion = 1.2.3\n")
    (verdir / "base" / "base.dust").write_text("function answer() -> i32:\n    return 42\n")
    (verdir / "app" / "dustinc.project").write_text("name = app\ndepend = ../base@1.2.3\n")
    (verdir / "app" / "main.dust").write_text(
        "import base\nfunction main():\n    print(base.answer())\n")
    r = invoke("run", str(verdir / "app"))
    check(root / "project" / "version-match", r.returncode == 0 and r.stdout == "42\n",
          f"exit {r.returncode}\n{r.stdout}{r.stderr}")
    (verdir / "app" / "dustinc.project").write_text("name = app\ndepend = ../base@9.9.9\n")
    r = invoke("check", str(verdir / "app"))
    check(root / "project" / "version-mismatch",
          r.returncode == 1 and "depended on as version 9.9.9" in r.stderr, r.stderr)
    (verdir / "base" / "dustinc.project").write_text("name = base\nversion = 1.2\n")
    r = invoke("check", str(verdir / "app"))
    check(root / "project" / "version-format",
          r.returncode == 1 and "looks like '1.2.3'" in r.stderr, r.stderr)

    # Network: a "depend" naming a URL is fetched with git and cached by revision.
    if shutil.which("git"):
        def git(*args, cwd):
            subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True)

        remote_src = pathlib.Path(tmp) / "remote-src"
        remote_src.mkdir()
        git("init", "-q", cwd=remote_src)
        git("config", "user.email", "test@test", cwd=remote_src)
        git("config", "user.name", "test", cwd=remote_src)
        (remote_src / "dustinc.project").write_text("name = remote\nversion = 1.0.0\n")
        (remote_src / "remote.dust").write_text("function answer() -> i32:\n    return 7\n")
        git("add", "-A", cwd=remote_src)
        git("commit", "-q", "-m", "x", cwd=remote_src)
        git("tag", "v1.0.0", cwd=remote_src)
        (remote_src / "remote.dust").write_text("function answer() -> i32:\n    return 8\n")
        git("commit", "-q", "-am", "y", cwd=remote_src)
        bare = pathlib.Path(tmp) / "remote.git"
        git("clone", "-q", "--bare", str(remote_src), str(bare), cwd=tmp)
        url = bare.resolve().as_uri()
        cache = pathlib.Path(tmp) / "package-cache"
        env = dict(os.environ, LOCALAPPDATA=str(cache), XDG_CACHE_HOME=str(cache))

        def run_remote_app(depend_line, label, expected):
            appdir = pathlib.Path(tmp) / f"remote-app-{label}"
            appdir.mkdir()
            (appdir / "dustinc.project").write_text(f"name = app\n{depend_line}\n")
            (appdir / "main.dust").write_text(
                "import remote\nfunction main():\n    print(remote.answer())\n")
            r = subprocess.run([dustinc, "run", str(appdir)], capture_output=True,
                               encoding="utf-8", errors="replace", timeout=120, env=env)
            check(root / "project" / f"remote-{label}",
                  r.returncode == 0 and r.stdout == expected,
                  f"exit {r.returncode}\n{r.stdout}{r.stderr}")

        run_remote_app(f"depend = {url}@v1.0.0", "tagged", "7\n")
        run_remote_app(f"depend = {url}", "head", "8\n")
        r = subprocess.run([dustinc, "check", str(pathlib.Path(tmp) / "remote-app-tagged")],
                           capture_output=True, encoding="utf-8", errors="replace", timeout=120,
                           env=env)
        check(root / "project" / "remote-cached", r.returncode == 0, f"{r.stdout}{r.stderr}")
        bad = pathlib.Path(tmp) / "remote-app-bad"
        bad.mkdir()
        (bad / "dustinc.project").write_text(f"name = app\ndepend = {url}@no-such-rev\n")
        (bad / "main.dust").write_text("function main():\n    pass\n")
        r = subprocess.run([dustinc, "check", str(bad)], capture_output=True, encoding="utf-8",
                           errors="replace", timeout=120, env=env)
        check(root / "project" / "remote-bad-rev",
              r.returncode == 1 and "cannot check out" in r.stderr, r.stderr)
    else:
        print("git not found: the remote-dependency tests are NOT run")

    # A debug build must compile for every program, and gdb must see the sources.
    for source in sorted((root / "run").glob("*.dust")):
        r = invoke("build", str(source), "--debug", "-o", exe, *cc)
        if r.returncode == 0:
            r = subprocess.run([exe], capture_output=True, encoding="utf-8", timeout=60, cwd=tmp)
        expected = source.with_suffix(".out").read_text(encoding="utf-8")
        check(source, r.returncode == 0 and r.stdout == expected,
              f"exit {r.returncode}\n{r.stdout}{r.stderr}", "debug")
    if shutil.which("gdb"):
        source = root / "debug" / "session.dust"
        r = invoke("build", str(source), "--debug", "-o", exe, *cc)
        if r.returncode == 0:
            r = subprocess.run(["gdb", "-batch", "-nx", "-ex", "break session.dust:4", "-ex",
                                "run", "-ex", "bt", "-ex", "print v_n", "-ex", "kill", exe],
                               capture_output=True, encoding="utf-8", errors="replace",
                               timeout=120)
        wanted = ["return result", "session.dust:9", "$1 = 1"]
        check(source, all(text in r.stdout for text in wanted), r.stdout + r.stderr, "gdb")
    else:
        print("gdb not found: debugging is NOT tested")

    # The kernel example boots in QEMU and answers typed commands.
    qemu = shutil.which("qemu-system-i386") or r"C:\Program Files\qemu\qemu-system-i386.exe"
    linker = shutil.which("ld.lld") or r"C:\Program Files\LLVM\bin\ld.lld.exe"
    if pathlib.Path(qemu).exists() and pathlib.Path(linker).exists():
        r = subprocess.run([sys.executable, str(root.parent / "tools" / "kernel.py"), "test"],
                           capture_output=True, encoding="utf-8", errors="replace", timeout=300)
        check(root.parent / "examples" / "kernel" / "kernel.dust", r.returncode == 0,
              r.stdout + r.stderr)
    else:
        print("kernel test skipped: no QEMU or ld.lld")

    # The same for ARM: the STM32 firmware in QEMU.
    qemu_arm = shutil.which("qemu-system-arm") or r"C:\Program Files\qemu\qemu-system-arm.exe"
    if pathlib.Path(qemu_arm).exists() and pathlib.Path(linker).exists():
        r = subprocess.run([sys.executable, str(root.parent / "tools" / "stm32.py"), "test"],
                           capture_output=True, encoding="utf-8", errors="replace", timeout=300)
        check(root.parent / "examples" / "stm32" / "main.dust", r.returncode == 0,
              r.stdout + r.stderr)
    else:
        print("ARM test skipped: no QEMU or ld.lld")

    # The compiler written in dustinc must still build itself.
    if os.name == "nt" and pathlib.Path(dustinc).parent.name == "Release":
        r = subprocess.run([sys.executable, str(root.parent / "selfhost" / "test.py")],
                           capture_output=True, encoding="utf-8", errors="replace", timeout=600)
        check(root.parent / "selfhost" / "dustc.dust", r.returncode == 0, r.stdout + r.stderr)

    # Several mistakes in one file: exactly these are reported, no follow-ups.
    for source in sorted((root / "multi").glob("*.dust")):
        r = invoke("check", str(source))
        found = [l for l in r.stderr.splitlines() if ": error:" in l or l.endswith("errors")]
        check(source, r.returncode == 1 and
              found == source.with_suffix(".out").read_text(encoding="utf-8").splitlines(),
              r.stderr)

    # asm() is for the C and LLVM backends; Cranelift has no inline assembly.
    source = root / "asm" / "inline_asm.dust"
    for backend, options in backends.items():
        r = invoke("build", str(source), "-o", exe, *options)
        if backend == "cranelift":
            check(source, r.returncode == 1 and "not available" in r.stderr, r.stderr, backend)
            continue
        if r.returncode == 0:
            r = subprocess.run([exe], capture_output=True, encoding="utf-8", timeout=60)
        check(source, r.returncode == 0 and r.stdout == "done\n",
              f"exit {r.returncode}\n{r.stdout}{r.stderr}", backend)

    # run_process() needs a real process, so it works only with the C backend.
    source = root / "process" / "process.dust"
    expected = source.with_suffix(".out").read_text(encoding="utf-8")
    for backend, options in backends.items():
        r = invoke("build", str(source), "-o", exe, *options)
        if backend != "c":
            check(source, r.returncode == 1 and "C backend" in r.stderr, r.stderr, backend)
            continue
        if r.returncode == 0:
            r = subprocess.run([exe], capture_output=True, encoding="utf-8", timeout=60)
        check(source, r.returncode == 0 and r.stdout == expected,
              f"exit {r.returncode}\n{r.stdout}{r.stderr}", backend)

    # ESP-IDF compiles with -Werror, so the generated C must not trip it.
    compiler = sys.argv[2] if len(sys.argv) > 2 else "gcc"
    generated = str(pathlib.Path(tmp) / "strict.c")
    for source in sorted((root / "run").glob("*.dust")):
        r = invoke("emit-c", str(source), "-o", generated)
        if r.returncode == 0:
            r = subprocess.run([compiler, "-std=c99", "-fsyntax-only", "-Wall", "-I", str(root.parent / "std"),
                                "-Werror=unused-label",
                                "-Werror=implicit-function-declaration", generated],
                               capture_output=True, encoding="utf-8", errors="replace", timeout=120)
        check(source, r.returncode == 0, f"strict C: exit {r.returncode}\n{r.stderr}")

    # ESP32 examples: checked here, built for real by tools/esp32.py.
    project = root.parent
    for source in sorted((project / "examples" / "esp32s3").glob("*.dust")):
        r = invoke("check", str(source), "--sdk", str(project / "sdk" / "esp32"))
        check(source, r.returncode == 0, f"exit {r.returncode}\n{r.stderr}")

    # MIR text for a program with a loop and a checked division.
    source = root / "mir" / "loop.dust"
    r = invoke("emit-mir", str(source))
    expected = source.with_suffix(".mir").read_text(encoding="utf-8")
    check(source, r.returncode == 0 and r.stdout.replace("\r\n", "\n") == expected,
          f"exit {r.returncode}\n{r.stdout}{r.stderr}")

print(f"{total - len(failed)}/{total} tests passed")
sys.exit(1 if failed or total == 0 else 0)
