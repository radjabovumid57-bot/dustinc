"""Builds examples/stm32 (STM32F100, Cortex-M3) and runs it in QEMU.

    python tools/stm32.py build   # build/stm32/firmware.elf and .bin
    python tools/stm32.py run     # its serial port in this terminal (Ctrl+A, X quits)
    python tools/stm32.py test    # types commands into it and checks the answers
"""
import pathlib
import re
import shutil
import socket
import subprocess
import sys
import time

root = pathlib.Path(__file__).resolve().parent.parent
source = root / "examples" / "stm32"
common = root / "examples" / "common"
out = root / "build" / "stm32"


def tool(name, folder):
    found = shutil.which(name) or pathlib.Path(folder) / f"{name}.exe"
    if not pathlib.Path(found).exists():
        sys.exit(f"{name} is not installed")
    return str(found)


def build(emulator=True):
    llvm = "C:/Program Files/LLVM/bin"
    clang = tool("clang", llvm)
    dustinc = str(root / "build" / "Release" / "dustinc.exe")
    out.mkdir(parents=True, exist_ok=True)
    subprocess.run([dustinc, "emit-c", str(source / "main.dust"), "--freestanding", "--heap",
                    "-o", str(out / "main.c")], check=True)
    flags = ["--target=thumbv7m-none-eabi", "-mcpu=cortex-m3", "-std=gnu99", "-Os",
             "-ffreestanding", "-fwrapv", "-fno-strict-aliasing", "-ffunction-sections",
             "-DHEAP_BYTES=3072u", "-I", str(source), "-I", str(common)]
    if emulator:
        flags.append("-DSEMIHOSTING")
    objects = []
    for code in (source / "startup.c", common / "heap.c", out / "main.c"):
        objects.append(str(out / f"{code.stem}.o"))
        subprocess.run([clang, *flags, "-c", str(code), "-o", objects[-1]], check=True)
    firmware = out / "firmware.elf"
    subprocess.run([tool("ld.lld", llvm), "--gc-sections", "-T", str(source / "linker.ld"),
                    *objects, "-o", str(firmware)], check=True)
    subprocess.run([tool("llvm-objcopy", llvm), "-O", "binary", str(firmware),
                    str(out / "firmware.bin")], check=True)
    return firmware


def qemu(firmware, serial):
    emulator = tool("qemu-system-arm", "C:/Program Files/qemu")
    return [emulator, "-M", "stm32vldiscovery", "-kernel", str(firmware), "-display", "none",
            "-semihosting-config", "enable=on,target=native", "-serial", serial,
            "-monitor", "none"]


def session(firmware, commands):
    """Sends the commands over the serial port; returns the answers and exit code."""
    with socket.socket() as server:
        server.bind(("127.0.0.1", 0))
        server.listen(1)
        server.settimeout(20)
        machine = subprocess.Popen(qemu(firmware, f"tcp:127.0.0.1:{server.getsockname()[1]}"))
        received = bytearray()
        try:
            line, _ = server.accept()
            line.settimeout(0.1)

            def wait_for(count):
                end = time.time() + 10
                while received.count(b"> ") < count and time.time() < end:
                    try:
                        data = line.recv(4096)
                        if not data:
                            return
                        received.extend(data)
                    except TimeoutError:
                        if machine.poll() is not None:
                            return
                    except ConnectionError:      # the emulator has ended
                        return

            for number, command in enumerate(commands):
                wait_for(number + 1)
                for byte in command.encode() + b"\r":
                    line.sendall(bytes([byte]))
                    time.sleep(0.01)
            wait_for(len(commands) + 1)
            try:
                code = machine.wait(timeout=10)
            except subprocess.TimeoutExpired:
                code = None
            line.close()
        finally:
            if machine.poll() is None:
                machine.kill()
                machine.wait()
    return received.decode(errors="replace").replace("\r", ""), code


def test(firmware):
    checks = []
    text, code = session(firmware, ["help", "echo hi arm", "nonx\be", "led on", "sleep", "stress",
                                    "mem", "uptime", "off"])
    print(text)
    checks.append(("boots", text.startswith("dustinc on STM32")))
    checks.append(("help", "help echo led uptime" in text))
    checks.append(("echo", "\nhi arm\n" in text))
    checks.append(("backspace and unknown", "unknown command" in text))
    checks.append(("led command", "> led on\nok\n" in text))
    slept = re.search(r"slept (\d+) ticks", text)
    checks.append(("timer interrupt", bool(slept) and 50 <= int(slept[1]) <= 55))
    stress = re.search(r"stress: before (\d+), after (\d+)", text)
    checks.append(("memory comes back", bool(stress) and stress[1] == stress[2]))
    checks.append(("mem", bool(re.search(r"memory: \d+ of 3072 bytes", text))))
    checks.append(("uptime", "uptime: " in text))
    checks.append(("off ends the machine", "bye" in text and code == 0))
    for command, wanted in (("crash", "division by zero"), ("fault", "cpu:3: processor fault")):
        text, code = session(firmware, [command])
        print(text)
        checks.append((command, "PANIC at " in text and wanted in text and code == 3))
    for name, ok in checks:
        print(("ok   " if ok else "FAIL ") + name)
    sys.exit(0 if all(ok for _, ok in checks) else 1)


if __name__ == "__main__":
    action = sys.argv[1] if len(sys.argv) > 1 else "build"
    if action not in ("build", "run", "test"):
        sys.exit(__doc__)
    image = build()
    if action == "run":
        subprocess.run(qemu(image, "mon:stdio")[:-2])
    elif action == "test":
        test(image)
    else:
        size = (out / "firmware.bin").stat().st_size
        print(f"{image}\n{out / 'firmware.bin'}: {size} bytes of flash")
