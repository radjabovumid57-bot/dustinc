"""Builds and runs the graphics tests against sdk/gfx_vk (Vulkan).

    python tools/vulkan.py test              # the three gfx tests, hidden windows
    python tools/vulkan.py run program.dust   # one program, a real window

Needs the Vulkan SDK (https://vulkan.lunarg.com/), with VULKAN_SDK set, for
its headers, vulkan-1.lib and glslc.exe (which the running program calls at
start-up to compile shaders to SPIR-V; point DUSTINC_GLSLC at it instead if
VULKAN_SDK is not set). It also needs a 64-bit mingw-w64 toolchain, since the
MinGW.org gcc this project otherwise builds with is 32-bit -- see directx.py,
which needs the same toolchain for the same reason.
"""
import os
import pathlib
import shutil
import subprocess
import sys

root = pathlib.Path(__file__).resolve().parent.parent
sdk = root / "sdk" / "gfx_vk"
dustinc = str(root / "build" / "Release" / "dustinc.exe")


def w64_gcc():
    places = [os.environ.get("DUSTINC_W64_GCC"), "D:/raylib/w64devkit/bin/gcc.exe",
              "C:/w64devkit/bin/gcc.exe", shutil.which("x86_64-w64-mingw32-gcc")]
    for place in filter(None, places):
        gcc = pathlib.Path(place)
        if gcc.exists():
            return gcc
    sys.exit("no 64-bit mingw-w64 toolchain was found; "
             "set DUSTINC_W64_GCC to its bin/gcc.exe (see this file's docstring)")


def vulkan_sdk():
    place = os.environ.get("VULKAN_SDK")
    if place and (pathlib.Path(place) / "Include" / "vulkan" / "vulkan.h").exists():
        return pathlib.Path(place)
    sys.exit("VULKAN_SDK is not set to a Vulkan SDK install (see this file's docstring)")


def env_for_build(gcc, vk_sdk):
    env = dict(os.environ)
    env["PATH"] = str(gcc.parent) + os.pathsep + env.get("PATH", "")
    env["CPATH"] = str(vk_sdk / "Include")
    env["LIBRARY_PATH"] = str(vk_sdk / "Lib")
    env.setdefault("VULKAN_SDK", str(vk_sdk))
    return env


def build(source, output, gcc, vk_sdk, extra_sdk=()):
    command = [dustinc, "build", str(source), "--sdk", str(sdk)]
    for folder in extra_sdk:
        command += ["--sdk", str(folder)]
    command += ["--cc", str(gcc), "-o", str(output)]
    r = subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace",
                       timeout=120, env=env_for_build(gcc, vk_sdk))
    return r.returncode == 0, r.stdout + r.stderr


def test():
    gcc, vk_sdk = w64_gcc(), vulkan_sdk()
    out = root / "build" / "vulkan"
    out.mkdir(parents=True, exist_ok=True)
    for asset in ("colors.png", "beep.wav", "pyramid.obj"):
        shutil.copy(root / "tests" / "gfx" / asset, out)
    passed = total = 0
    for name in ("pixels", "media", "scene"):
        total += 1
        source = root / "tests" / "gfx" / f"{name}.dust"
        program = out / f"{name}.exe"
        ok, detail = build(source, program, gcc, vk_sdk)
        if ok:
            r = subprocess.run([str(program)], cwd=out, capture_output=True, encoding="utf-8",
                               errors="replace", timeout=60,
                               env=env_for_build(gcc, vk_sdk))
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
    gcc, vk_sdk = w64_gcc(), vulkan_sdk()
    out = root / "build" / "vulkan"
    out.mkdir(parents=True, exist_ok=True)
    program = out / "program.exe"
    extra_sdk = [source.parent] if (source.parent / "dustinc.project").exists() else []
    ok, detail = build(source, program, gcc, vk_sdk, extra_sdk)
    if not ok:
        sys.exit(detail)
    return subprocess.run([str(program)], cwd=out, env=env_for_build(gcc, vk_sdk)).returncode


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
