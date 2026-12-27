"""Copies the project to a Linux machine over SSH, builds it there and runs the tests.

    python tools/linux.py test
    python tools/linux.py ssh "command"     # run something in the copy

The machine comes from DUSTINC_LINUX (user@host) and DUSTINC_LINUX_PORT; the key
from DUSTINC_LINUX_KEY, by default ~/.ssh/dustinc_vm. Only ~/dustinc is written.
"""
import io
import os
import pathlib
import subprocess
import sys
import tarfile

root = pathlib.Path(__file__).resolve().parent.parent
LEFT_OUT = {"build", "target", ".dustinc-build", "__pycache__", ".git", ".vscode"}


def ssh(command, data=None):
    host = os.environ.get("DUSTINC_LINUX", "user@127.0.0.1")
    port = os.environ.get("DUSTINC_LINUX_PORT", "2222")
    key = os.environ.get("DUSTINC_LINUX_KEY", str(pathlib.Path.home() / ".ssh" / "dustinc_vm"))
    return subprocess.run(["ssh", "-p", port, "-i", key, "-o", "BatchMode=yes",
                           "-o", "ConnectTimeout=10", host, command], input=data).returncode


def copy():
    packed = io.BytesIO()
    with tarfile.open(fileobj=packed, mode="w:gz") as tar:
        for path in sorted(root.rglob("*")):
            inside = path.relative_to(root)
            if path.is_file() and not LEFT_OUT & set(inside.parts) and path.suffix != ".exe":
                tar.add(path, arcname=inside.as_posix())
    # The old sources go, the build directory stays.
    return ssh("mkdir -p ~/dustinc/tree && "
               "find ~/dustinc/tree -mindepth 1 -maxdepth 1 ! -name build -exec rm -rf {} + && "
               "tar -xzf - -C ~/dustinc/tree", packed.getvalue())


def main():
    action = sys.argv[1] if len(sys.argv) > 1 else "test"
    if action not in ("test", "ssh"):
        sys.exit(__doc__)
    if copy():
        sys.exit("cannot copy the project to the Linux machine")
    if action == "ssh":
        sys.exit(ssh("cd ~/dustinc/tree && " + sys.argv[2]))
    sys.exit(ssh("cd ~/dustinc/tree && "
                 "cmake -S . -B build -DCMAKE_BUILD_TYPE=Release > /dev/null && "
                 "cmake --build build -j2 2>&1 | grep -E 'error|warning' ; "
                 "python3 tests/run_tests.py"))


if __name__ == "__main__":
    main()
