"""Builds and runs the graphics tests against sdk/gfx_dx (Direct3D 11).

    python tools/directx.py test              # the three gfx tests, hidden windows
    python tools/directx.py run program.dust   # one program, a real window

Needs a 64-bit mingw-w64 toolchain with the Direct3D 11 headers and import
libraries (d3d11.h, libd3d11.a, libdxgi.a, libd3dcompiler.a) -- the MinGW.org
gcc this project otherwise builds with is 32-bit and has none of these, so a
separate, newer toolchain is required for this one sdk. w64devkit
(https://github.com/skeeto/w64devkit) is one such toolchain; point
DUSTINC_W64_GCC at its bin/gcc.exe, or install it at one of the usual places.
Windows itself ships d3dcompiler_47.dll, which this links against.
"""
import os
import pathlib
import shutil
import subprocess
import sys

root = pathlib.Path(__file__).resolve().parent.parent
sdk = root / "sdk" / "gfx_dx"
dustinc = str(root / "build" / "Release" / "dustinc.exe")


def w64_gcc():
    places = [os.environ.get("DUSTINC_W64_GCC"), "D:/raylib/w64devkit/bin/gcc.exe",
              "C:/w64devkit/bin/gcc.exe", shutil.which("x86_64-w64-mingw32-gcc")]
    for place in filter(None, places):
        gcc = pathlib.Path(place)
        if gcc.exists() and (gcc.parent.parent / "x86_64-w64-mingw32" / "include" /
                             "d3d11.h").exists():
            return gcc
    sys.exit("no 64-bit mingw-w64 toolchain with Direct3D 11 headers was found; "
             "set DUSTINC_W64_GCC to its bin/gcc.exe (see this file's docstring)")


def env_with_toolchain_first(gcc):
    env = dict(os.environ)
    env["PATH"] = str(gcc.parent) + os.pathsep + env.get("PATH", "")
    return env


def build(source, output, gcc, extra_sdk=()):
    command = [dustinc, "build", str(source), "--sdk", str(sdk)]
    for folder in extra_sdk:
        command += ["--sdk", str(folder)]
    command += ["--cc", str(gcc), "-o", str(output)]
    r = subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace",
                       timeout=120, env=env_with_toolchain_first(gcc))
    return r.returncode == 0, r.stdout + r.stderr


def test():
    gcc = w64_gcc()
    out = root / "build" / "directx"
    out.mkdir(parents=True, exist_ok=True)
    for asset in ("colors.png", "beep.wav", "pyramid.obj"):
        shutil.copy(root / "tests" / "gfx" / asset, out)
    passed = total = 0
    for name in ("pixels", "media", "scene"):
        total += 1
        source = root / "tests" / "gfx" / f"{name}.dust"
        program = out / f"{name}.exe"
        ok, detail = build(source, program, gcc)
        if ok:
            r = subprocess.run([str(program)], cwd=out, capture_output=True, encoding="utf-8",
                               errors="replace", timeout=60)
            expected = source.with_suffix(".out").read_text(encoding="utf-8")
            ok = r.returncode == 0 and r.stdout.replace("\r\n", "\n") == expected
            detail = f"exit {r.returncode}\n{r.stdout}{r.stderr}"
        if ok:
            passed += 1
            print("ok  ", source.name)
        else:
            print(f"FAIL {source.name}\n{detail}")
    print(f"{passed}/{total} passed")
    return 0 if passed == total else 1


def run(source):
    gcc = w64_gcc()
    out = root / "build" / "directx"
    out.mkdir(parents=True, exist_ok=True)
    program = out / "program.exe"
    extra_sdk = [source.parent] if (source.parent / "dustinc.project").exists() else []
    ok, detail = build(source, program, gcc, extra_sdk)
    if not ok:
        sys.exit(detail)
    return subprocess.run([str(program)], cwd=out).returncode


def main():
    action = sys.argv[1] if len(sys.argv) > 1 else "test"
    if action == "test":
        return test()
    if action == "run" and len(sys.argv) > 2:
        return run(pathlib.Path(sys.argv[2]).resolve())
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
