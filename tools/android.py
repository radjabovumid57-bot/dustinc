"""Builds the test programs for Android and runs them on the connected phone.

    python tools/android.py test               # ARM64 phone over USB, USB debugging on
    python tools/android.py build              # only compile, no phone needed
    python tools/android.py run program.dust   # one program, output in this terminal

    python tools/android.py apk program.dust       # an app: build/android/<name>.apk
    python tools/android.py install program.dust   # ... put it on the phone and start it
    python tools/android.py test-gfx               # the graphics tests, as apps
        --landscape, --assets folder (files the program opens), --title text

Needs the Android NDK (ANDROID_NDK_HOME, or a usual place) and adb; an app also
needs the SDK's build-tools and Java. `test`, `build` and `run` install nothing;
test-gfx removes its apps afterwards. Apps use sdk/gfx for the screen.
"""
import argparse
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import time
import zipfile
import zlib

root = pathlib.Path(__file__).resolve().parent.parent
out = root / "build" / "android"
exe_suffix = ".exe" if os.name == "nt" else ""
dustinc = str(root / "build" / ("Release" if os.name == "nt" else "") / ("dustinc" + exe_suffix))
TARGET = "aarch64-linux-android24"       # Android 7 and newer
PHONE = "/data/local/tmp/dustinc-test"


def sdk():
    for name in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        if os.environ.get(name):
            return pathlib.Path(os.environ[name])
    return pathlib.Path(os.environ.get("LOCALAPPDATA", "")) / "Android" / "Sdk"


def ndk_clang():
    places = [os.environ.get("ANDROID_NDK_HOME"), sdk() / "ndk",
              pathlib.Path.home() / "Downloads" / "ndk", "D:/Users/Пользователь/Downloads/ndk"]
    for place in filter(None, places):
        place = pathlib.Path(place)
        for ndk in [place, *sorted(place.glob("*"), reverse=True)]:
            found = list(ndk.glob("toolchains/llvm/prebuilt/*/bin/clang" + exe_suffix))
            if found:
                return str(found[0])
    sys.exit("the Android NDK was not found; set ANDROID_NDK_HOME")


def adb(*args, **options):
    program = shutil.which("adb") or str(sdk() / "platform-tools" / ("adb" + exe_suffix))
    return subprocess.run([program, *args], capture_output=True, encoding="utf-8",
                          errors="replace", timeout=120, **options)


def build(source, name, backend):
    program = out / name
    r = subprocess.run([dustinc, "build", str(source), "--target", TARGET, "--cc", ndk_clang(),
                        "--backend", backend, "-o", str(program)],
                       capture_output=True, encoding="utf-8", errors="replace", timeout=180)
    return (program, "") if r.returncode == 0 else (None, r.stderr)


def on_phone(program, stdin=""):
    pushed = adb("push", str(program), f"{PHONE}/{program.name}")
    if pushed.returncode != 0:
        sys.exit("cannot copy to the phone: " + pushed.stderr + pushed.stdout)
    return adb("shell", f"cd {PHONE} && chmod 755 {program.name} && "
                        f"DUST_LEAK_CHECK=1 ./{program.name}", input=stdin)


def tests():
    """(source, kind, expected) of every test program that can run on a phone."""
    for folder in ("run", "input"):
        for source in sorted((root / "tests" / folder).glob("*.dust")):
            yield source, folder, source.with_suffix(".out").read_text(encoding="utf-8")
    for source in sorted((root / "tests" / "panics").glob("*.dust")):
        yield source, "panics", source.read_text(encoding="utf-8").splitlines()[0][2:]


# ---- apps ----

APP_TARGET = "aarch64-linux-android26"   # Android 8: the first with AAudio


def tool(folder, name):
    found = sorted((sdk() / folder).glob("*/" + name))
    if not found:
        sys.exit(f"{name} was not found in the Android SDK ({folder})")
    return str(found[-1])


def java_home():
    places = [os.environ.get("JAVA_HOME"), "C:/Program Files/Android/Android Studio/jbr"]
    for place in filter(None, places):
        if (pathlib.Path(place) / "bin" / ("java" + exe_suffix)).exists():
            return str(place)
    sys.exit("Java was not found; set JAVA_HOME")


def must(command, **options):
    r = subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace",
                       timeout=600, **options)
    if r.returncode != 0:
        sys.exit(f"{pathlib.Path(command[0]).name} failed:\n{r.stdout}{r.stderr}")


def icon(path):
    """A firefly on a night sky, written without any library."""
    size = 192
    rows = bytearray()
    for y in range(size):
        rows.append(0)
        for x in range(size):
            far = ((x - 96) ** 2 + (y - 104) ** 2) ** 0.5
            glow = max(0.0, 1.0 - far / 80) ** 1.5
            color = [int(a + (b - a) * glow) for a, b in zip((14, 16, 38), (255, 228, 92))]
            for wing in (60, 132):
                if (x - wing) ** 2 / 28 ** 2 + (y - 68) ** 2 / 18 ** 2 < 1:
                    color = [200, 215, 240]
            rows += bytes(color + [255])

    def chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data +
                struct.pack(">I", zlib.crc32(kind + data)))

    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b""))


MANIFEST = """<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="{package}"
    android:versionCode="1" android:versionName="1.0">
    <uses-sdk android:minSdkVersion="26" android:targetSdkVersion="36" />
    <uses-feature android:glEsVersion="0x00030000" android:required="true" />
    <application android:label="{title}" android:icon="@mipmap/icon" android:hasCode="false"
        android:extractNativeLibs="true" android:enableOnBackInvokedCallback="false">
        <activity android:name="android.app.NativeActivity" android:exported="true"
            android:screenOrientation="{orientation}"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden"
            android:theme="@android:style/Theme.NoTitleBar.Fullscreen">
            <meta-data android:name="android.app.lib_name" android:value="main" />
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
    </application>
</manifest>
"""


def make_apk(source, title=None, landscape=False, assets=None, leaks=False, name=None,
             search=()):
    """Returns (apk, package name)."""
    name = name or re.sub(r"[^a-z0-9]", "", source.stem.lower()) or "app"
    package = f"dev.dustinc.{'a' + name if name[0].isdigit() else name}"
    work = out / f"app-{name}"
    shutil.rmtree(work, ignore_errors=True)
    (work / "res" / "mipmap-xxxhdpi").mkdir(parents=True)

    code = work / "main.c"
    gfx = root / "sdk" / "gfx"
    command = [dustinc, "emit-c", str(source), "-o", str(code)]
    for folder in (gfx, *search):
        command += ["--sdk", str(folder)]
    must(command)
    text = code.read_text(encoding="utf-8")
    headers = re.findall(r'#include [<"](\w+)\.h[>"]', text)
    if "gfx" not in headers:
        sys.exit("an app shows nothing without a window: the program must import gfx")
    clang = ndk_clang()
    glue = (pathlib.Path(clang).parents[5] / "sources" / "android" / "native_app_glue")
    # The C file behind every header the program includes.
    sources = [code, gfx / "app_android.c", glue / "android_native_app_glue.c"]
    for header in headers:
        sources += [folder / f"{header}.c" for folder in (gfx, root / "std")
                    if (folder / f"{header}.c").exists()]
    flags = [f"--target={APP_TARGET}", "-std=gnu99", "-O2", "-fPIC", "-fwrapv",
             "-fno-strict-aliasing", "-I", str(gfx), "-I", str(root / "std"), "-I", str(glue)]
    if leaks:
        flags.append("-DDUST_CHECK_LEAKS")
    objects = []
    for c in sources:
        objects.append(str(work / f"{c.stem}.o"))
        extra = [] if c.name.startswith(("app_android", "android_native")) else ["-Dexit=app_exit"]
        if c == code:
            extra.append("-Dmain=dust_program")
        must([clang, *flags, *extra, "-c", str(c), "-o", objects[-1]])
    library = work / "libmain.so"
    must([clang, f"--target={APP_TARGET}", "-shared", "-u", "ANativeActivity_onCreate",
          "-Wl,-z,max-page-size=16384", "-Wl,--no-undefined", *objects, "-o", str(library),
          "-lEGL", "-lGLESv3", "-landroid", "-llog", "-ljnigraphics", "-laaudio", "-lm"])

    icon(work / "res" / "mipmap-xxxhdpi" / "icon.png")
    label = (title or source.stem).replace("&", "&amp;").replace('"', "&quot;").replace("<", "&lt;")
    (work / "AndroidManifest.xml").write_text(MANIFEST.format(
        package=package, title=label,
        orientation="sensorLandscape" if landscape else "portrait"), encoding="utf-8")
    aapt = tool("build-tools", "aapt2" + exe_suffix)
    must([aapt, "compile", "--dir", str(work / "res"), "-o", str(work / "res.zip")])
    link = [aapt, "link", "-I", tool("platforms", "android.jar"), "--manifest",
            str(work / "AndroidManifest.xml"), "-o", str(work / "base.apk"), str(work / "res.zip")]
    if assets:
        link += ["-A", str(assets)]
    must(link)
    with zipfile.ZipFile(work / "base.apk", "a", zipfile.ZIP_DEFLATED) as apk:
        apk.write(library, "lib/arm64-v8a/libmain.so")
    apk = out / f"{name}.apk"
    must([tool("build-tools", "zipalign" + exe_suffix), "-f", "4", str(work / "base.apk"),
          str(apk)])
    # Signed with the key every Android developer has for testing.
    java = dict(os.environ, JAVA_HOME=java_home())
    key = pathlib.Path.home() / ".android" / "debug.keystore"
    if not key.exists():
        key.parent.mkdir(exist_ok=True)
        must([str(pathlib.Path(java_home()) / "bin" / "keytool"), "-genkeypair", "-keystore",
              str(key), "-storepass", "android", "-keypass", "android", "-alias",
              "androiddebugkey", "-keyalg", "RSA", "-validity", "10000", "-dname",
              "CN=Android Debug"])
    signer = tool("build-tools", "apksigner.bat" if os.name == "nt" else "apksigner")
    must([signer, "sign", "--ks", str(key), "--ks-pass", "pass:android", str(apk)], env=java)
    return apk, package


def install(apk):
    r = adb("install", "-r", str(apk))
    if "Success" not in r.stdout:
        sys.exit("the phone did not install the app:\n" + r.stdout + r.stderr +
                 "\nOn Xiaomi phones turn on 'Install via USB' among the developer options "
                 "and accept the question on the screen.")


def start(package):
    adb("shell", "am", "force-stop", package)
    r = adb("shell", "am", "start", "-n", f"{package}/android.app.NativeActivity")
    if r.returncode != 0 or "Error" in r.stdout + r.stderr:
        sys.exit("cannot start the app:\n" + r.stdout + r.stderr)


def output_of(package, seconds=60):
    """Starts the app and returns what it printed, and its exit code."""
    adb("logcat", "-c")
    start(package)
    end = time.time() + seconds
    lines = []
    while time.time() < end:
        time.sleep(1)
        lines = [line for line in adb("logcat", "-d", "-v", "raw", "-s", "dustinc:I").stdout
                 .splitlines() if not line.startswith("--------- ")
                 # the graphics driver of some phones talks to the same output
                 and not re.match(r"\[\d+\.\d+\] \(Thread-\d+\)", line)]
        ended = [line for line in lines if line.startswith("program ended with ")]
        if ended:
            return "".join(line + "\n" for line in lines[:lines.index(ended[0])]), \
                int(ended[0].split()[-1])
    return "".join(line + "\n" for line in lines), None


def test_gfx():
    folder = root / "tests" / "gfx"
    assets = out / "gfx-assets"
    shutil.rmtree(assets, ignore_errors=True)
    assets.mkdir(parents=True)
    for file in folder.iterdir():
        if file.suffix in (".png", ".wav", ".obj"):
            shutil.copy(file, assets)
    passed = 0
    # game.dust checks the rules of a game and opens no window.
    programs = [p for p in sorted(folder.glob("*.dust"))
                if re.search(r"^import gfx", p.read_text(encoding="utf-8"), re.M)]
    for source in programs:
        apk, package = make_apk(source, assets=assets, leaks=True, name="test" + source.stem)
        install(apk)
        try:
            text, code = output_of(package)
        finally:
            adb("uninstall", package)
        expected = source.with_suffix(".out").read_text(encoding="utf-8")
        if code == 0 and text == expected:
            passed += 1
            print("ok  ", source.name)
        else:
            print(f"FAIL {source.name}: exit {code}\n{text}")
            if code is None:
                print("No answer: is the phone's screen on and unlocked?")
    print(f"{passed}/{len(programs)} passed on the phone")
    return 0 if passed == len(programs) else 1


def check_phone():
    state = adb("get-state")
    if state.stdout.strip() != "device":
        sys.exit("no usable phone: " + (state.stderr or state.stdout).strip() +
                 "\nTurn on USB debugging and allow this computer on the phone's screen.")


def main():
    action = sys.argv[1] if len(sys.argv) > 1 else "test"
    if action in ("apk", "install", "test-gfx"):
        out.mkdir(parents=True, exist_ok=True)
        if action != "apk":
            check_phone()
        if action == "test-gfx":
            return test_gfx()
        parser = argparse.ArgumentParser(prog="android.py " + action)
        parser.add_argument("source", type=pathlib.Path)
        parser.add_argument("--title")
        parser.add_argument("--landscape", action="store_true")
        parser.add_argument("--assets", type=pathlib.Path)
        options = parser.parse_args(sys.argv[2:])
        apk, package = make_apk(options.source.resolve(), options.title, options.landscape,
                                options.assets and options.assets.resolve())
        print(f"{apk}: {apk.stat().st_size // 1024} KiB")
        if action == "install":
            install(apk)
            start(package)
            print(f"installed and started {package}; remove it like any other app")
        return 0
    if action not in ("test", "build", "run") or (action == "run" and len(sys.argv) < 3):
        sys.exit(__doc__)
    out.mkdir(parents=True, exist_ok=True)
    if action != "build":
        check_phone()
        adb("shell", f"mkdir -p {PHONE}")
    try:
        if action == "run":
            program, error = build(pathlib.Path(sys.argv[2]).resolve(), "program", "c")
            if not program:
                sys.exit(error)
            r = on_phone(program)
            sys.stdout.write(r.stdout)
            sys.stderr.write(r.stderr)
            return r.returncode
        passed = total = 0
        for backend in ("c", "llvm"):
            for source, kind, expected in tests():
                total += 1
                program, detail = build(source, f"{kind}_{source.stem}_{backend}", backend)
                ok = program is not None
                if ok and action == "test":
                    stdin = (source.with_suffix(".in").read_text(encoding="utf-8")
                             if kind == "input" else "")
                    r = on_phone(program, stdin)
                    if kind == "panics":
                        ok = r.returncode == 101 and expected in r.stderr
                    else:
                        ok = r.returncode == 0 and r.stdout == expected
                    detail = f"exit {r.returncode}\n{r.stdout}{r.stderr}"
                if ok:
                    passed += 1
                else:
                    print(f"FAIL {kind}/{source.name} {backend}\n{detail}")
        word = "built" if action == "build" else "passed on the phone"
        print(f"{passed}/{total} {word}")
        return 0 if passed == total else 1
    finally:
        if action != "build":
            adb("shell", f"rm -rf {PHONE}")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
