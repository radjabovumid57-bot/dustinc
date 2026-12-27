"""Builds examples/kernel and runs it in QEMU.

    python tools/kernel.py build     # build/kernel/kernel.elf
    python tools/kernel.py run       # a window with the kernel
    python tools/kernel.py test      # types commands into it and checks the answers
"""
import os
import pathlib
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

root = pathlib.Path(__file__).resolve().parent.parent
source = root / "examples" / "kernel"
out = root / "build" / "kernel"


def tool(name, folder):
    found = shutil.which(name) or pathlib.Path(folder) / f"{name}.exe"
    if not pathlib.Path(found).exists():
        sys.exit(f"{name} is not installed")
    return str(found)


def build():
    clang = tool("clang", "C:/Program Files/LLVM/bin")
    linker = tool("ld.lld", "C:/Program Files/LLVM/bin")
    dustinc = str(root / "build" / "Release" / "dustinc.exe")
    out.mkdir(parents=True, exist_ok=True)
    subprocess.run([dustinc, "emit-c", str(source / "kernel.dust"), "--freestanding", "--heap", "--tasks",
                    "-o", str(out / "kernel.c")], check=True)
    flags = ["--target=i686-elf", "-std=c99", "-O2", "-ffreestanding", "-fno-pic", "-fwrapv",
             "-fno-strict-aliasing", "-fno-stack-protector", "-mgeneral-regs-only",
             "-I", str(source), "-I", str(root / "examples" / "common")]
    objects = []
    for code in (source / "boot.c", source / "interrupts.c", root / "examples" / "common" / "heap.c",
                 source / "tasks.c", out / "kernel.c"):
        objects.append(str(out / f"{code.stem}.o"))
        subprocess.run([clang, *flags, "-c", str(code), "-o", str(out / f"{code.stem}.o")],
                       check=True)
    kernel = out / "kernel.elf"
    subprocess.run([linker, "-T", str(source / "linker.ld"), *objects, "-o", str(kernel)],
                   check=True)
    return kernel


def qemu(kernel, *extra):
    emulator = tool("qemu-system-i386", "C:/Program Files/qemu")
    return [emulator, "-kernel", str(kernel), "-m", "64", "-no-reboot",
            "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04", *extra]


def disk_image(path):
    """A blank 1 MiB disk; an existing one is left as it is."""
    if not path.exists():
        path.write_bytes(bytes(1 << 20))
    return ["-drive", f"file={path.as_posix()},format=raw,if=ide"]


def session(kernel, commands, screenshot=None, disk=None):
    """Types the commands; returns what came out of the serial port and the exit code."""
    with tempfile.TemporaryDirectory() as tmp, socket.socket() as server:
        log = pathlib.Path(tmp) / "serial.txt"
        # QEMU connects back to us, so no port has to be guessed.
        server.bind(("127.0.0.1", 0))
        server.listen(1)
        server.settimeout(20)
        port = server.getsockname()[1]
        machine = subprocess.Popen(qemu(kernel, "-display", "none", "-serial", f"file:{log}",
                                        "-monitor", f"tcp:127.0.0.1:{port}",
                                        *(disk_image(disk) if disk else [])))
        try:
            monitor, _ = server.accept()

            def seen(text):
                for _ in range(200):
                    if log.exists() and text in log.read_text(errors="replace"):
                        return True
                    if machine.poll() is not None:
                        return False
                    time.sleep(0.05)
                return False

            names = {" ": "spc", "\n": "ret", "\b": "backspace", ".": "dot"}
            seen("> ")
            for command in commands:
                before = log.read_text(errors="replace").count("> ")
                for key in command:
                    monitor.sendall(f"sendkey {names.get(key, key)}\n".encode())
                    time.sleep(0.15)
                for _ in range(100):
                    if machine.poll() is not None or log.read_text(errors="replace").count("> ") > before:
                        break
                    time.sleep(0.05)
            if screenshot and machine.poll() is None:
                monitor.sendall(f"screendump {pathlib.Path(screenshot).as_posix()}\n".encode())
                time.sleep(1)
            try:
                code = machine.wait(timeout=10)
            except subprocess.TimeoutExpired:
                code = None
            monitor.close()
        finally:
            if machine.poll() is None:
                machine.kill()
                machine.wait()
        return log.read_text(errors="replace").replace("\r", ""), code


def test(kernel):
    os.chdir(root)  # see the note about paths below
    checks = []
    text, code = session(kernel, ["help\n", "nonx\be\n", "echo hi there\n", "sleep\n",
                                  "stress\n", "history\n", "uptime\n", "mem\n", "off\n"])
    print(text)
    checks.append(("boots", text.startswith("dustinc kernel")))
    checks.append(("help", "commands: help, echo TEXT" in text))
    checks.append(("backspace and unknown", "unknown command, try help" in text))
    checks.append(("echo", "\nhi there\n" in text))
    slept = re.search(r"slept (\d+) ticks", text)
    checks.append(("timer", bool(slept) and 100 <= int(slept[1]) <= 110))
    stress = re.search(r"stress: before (\d+), after (\d+)", text)
    checks.append(("memory comes back", bool(stress) and stress[1] == stress[2]))
    checks.append(("history", "  none\n  echo hi there\n  sleep\n" in text))
    checks.append(("uptime", bool(re.search(r"uptime: [1-9]\d* s", text))))
    checks.append(("mem", bool(re.search(r"memory: [1-9]\d* of 4194304 bytes", text))))
    checks.append(("off ends the machine", "bye" in text and code == 1))
    text, code = session(kernel, ["mem\n", "tasks\n", "busy\n", "primes\n", "tasks\n",
                                  "mem\n", "off\n"])
    print(text)
    checks.append(("tasks take turns", text.count("tasks: a1 a2 b1 a3 b2 b3") == 2))
    checks.append(("preemption", "woke while hog was busy\nhog done" in text))
    checks.append(("join", "primes below 40000: 4203" in text))
    used = [int(n) for n in re.findall(r"memory: (\d+) of", text)]
    # The history of five more commands is all that may stay.
    checks.append(("tasks give memory back", len(used) == 2 and used[1] - used[0] < 200))
    text, code = session(kernel, ["ls\n", "off\n"])
    checks.append(("without a disk", "no file system" in text and code == 1))
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        disk = pathlib.Path(tmp).relative_to(root) / "disk.img"
        text, code = session(kernel, ["ls\n", "format\n", "ls\n", "write a.txt hello disk\n",
                                      "write b second\n", "append a.txt more\n", "ls\n",
                                      "rm b\n", "cat b\n", "off\n"], disk=disk)
        print(text)
        checks.append(("a blank disk is not touched unasked", "no file system" in text))
        checks.append(("format", "> ls\n0 files\n" in text))
        checks.append(("write and list", "2 files\n  a.txt 15\n  b 6\n" in text))
        checks.append(("remove", "> cat b\nno such file\n" in text))
        # A second start of the machine reads what the first one wrote.
        text, code = session(kernel, ["ls\n", "cat a.txt\n", "off\n"], disk=disk)
        print(text)
        checks.append(("files survive a restart",
                       "1 files\n  a.txt 15\n" in text and "hello disk\nmore\n" in text))
        checks.append(("on the disk itself", disk.read_bytes()[:4] == b"DFS1" and
                       b"hello disk\nmore" in disk.read_bytes()))
    # A file over several sectors, put on the disk from here: the kernel must read
    # it whole and write it back with a line added.
    big = "".join(f"line {i:03}\n" for i in range(150))
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        disk = pathlib.Path(tmp).relative_to(root) / "disk.img"
        image = bytearray(1 << 20)
        image[:4] = b"DFS1"
        image[512:536] = b"big".ljust(24, b"\0")  # entry 0: name, then size
        image[536:538] = len(big).to_bytes(2, "little")
        image[8 * 512:8 * 512 + len(big)] = big.encode()
        disk.write_bytes(image)
        text, code = session(kernel, ["cat big\n", "append big end\n", "off\n"], disk=disk)
        checks.append(("a long file is read", big in text))
        image = disk.read_bytes()
        wanted = (big + "\nend").encode()
        checks.append(("a long file is written",
                       image[8 * 512:8 * 512 + len(wanted)] == wanted and
                       int.from_bytes(image[536:538], "little") == len(wanted)))
    for command, wanted in (("crash\n", "division by zero"), ("trap\n", "cpu:6: processor exception")):
        text, code = session(kernel, [command])
        print(text)
        checks.append((command.strip(), "KERNEL PANIC at " in text and wanted in text and code == 3))
    for name, ok in checks:
        print(("ok   " if ok else "FAIL ") + name)
    sys.exit(0 if all(ok for _, ok in checks) else 1)


if __name__ == "__main__":
    action = sys.argv[1] if len(sys.argv) > 1 else "build"
    if action not in ("build", "run", "test"):
        sys.exit(__doc__)
    image = build()
    if action == "run":
        # A relative path: QEMU on Windows mishandles some letters in full ones.
        os.chdir(root)
        disk = out.relative_to(root) / "disk.img"
        subprocess.run(qemu(image, "-serial", "stdio", *disk_image(disk)))
    elif action == "test":
        test(image)
    else:
        print(image)
