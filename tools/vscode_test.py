"""Tests tools/vscode inside a real VS Code, apart from your settings and extensions.
A window appears for a few seconds.

    python tools/vscode_test.py
"""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parent.parent
command = shutil.which("code")
if not command:
    sys.exit("VS Code is not installed")
program = pathlib.Path(command).resolve().parent.parent / "Code.exe"
if not program.exists():
    program = pathlib.Path(command)

with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
    tmp = pathlib.Path(tmp)
    work = tmp / "work"
    work.mkdir()
    (work / "helper.dust").write_text("# Twice the number.\nfunction double(x: int) -> int:\n    return x * 2\n",
                                      encoding="utf-8")
    (work / "main.dust").write_text("import helper\n\nfunction main():\n    print(helper.double(21))\n",
                                    encoding="utf-8")
    settings = tmp / "user" / "User"
    settings.mkdir(parents=True)
    compiler = root / "build" / "Release" / "dustinc.exe"
    (settings / "settings.json").write_text(
        '{"dustinc.compiler": "%s"}' % compiler.as_posix(), encoding="utf-8")
    environment = dict(os.environ, DUSTINC_TEST_DIR=str(work))
    environment.pop("ELECTRON_RUN_AS_NODE", None)
    subprocess.run([str(program), str(work), f"--extensionDevelopmentPath={root / 'tools' / 'vscode'}",
                    f"--extensionTestsPath={root / 'tests' / 'vscode' / 'run.js'}",
                    f"--user-data-dir={tmp / 'user'}", f"--extensions-dir={tmp / 'extensions'}",
                    "--disable-extensions", "--disable-workspace-trust", "--skip-welcome",
                    "--skip-release-notes"], env=environment, timeout=180)
    results = work / "results.txt"
    text = results.read_text(encoding="utf-8") if results.exists() else "FAIL the tests did not run\n"
print(text, end="")
sys.exit(1 if "FAIL" in text else 0)
