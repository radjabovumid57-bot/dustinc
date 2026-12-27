"""Compares the GPU benchmark (hidden 1280x720 OpenGL window, heavy fragment
shader) on C, C++, Rust, dust and Python (Windows + NVIDIA).

    python bench/run_gpu.py [runs]

GPU milliseconds come from the program itself (gfx_time around 12000 frames,
each followed by glReadPixels so the GPU has finished). GPU utilisation and
memory are sampled with nvidia-smi while the program runs.
"""
import json
import subprocess
import sys
import threading
import time

from run_all import cc, cxx, dustinc, here, out, python, root, rust_linker, rustc, used

sdk = root / "sdk" / "gfx"
dll = out / "gfx.dll"


def run_checked(command):
    r = subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace")
    if r.returncode != 0:
        raise RuntimeError("command failed:\n  " + " ".join(str(c) for c in command)
                           + "\n" + r.stderr[:1200])
    return r


def sample_gpu(stop, samples):
    while not stop.is_set():
        try:
            r = subprocess.run(["nvidia-smi", "--query-gpu=utilization.gpu,memory.used",
                                "--format=csv,noheader,nounits"],
                               capture_output=True, encoding="utf-8", timeout=5)
            if r.returncode == 0 and r.stdout.strip():
                line = r.stdout.strip().splitlines()[0]
                util, memory = (float(x.strip()) for x in line.split(",")[:2])
                samples.append((util, memory))
        except Exception:
            pass
        stop.wait(0.05)


def measure_gpu(command, runs):
    samples = []
    outputs = []
    for _ in range(runs):
        gpu_samples = []
        stop = threading.Event()
        sampler = threading.Thread(target=sample_gpu, args=(stop, gpu_samples), daemon=True)
        sampler.start()
        start = time.perf_counter()
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        output, errors = process.communicate(timeout=900)
        wall = time.perf_counter() - start
        stop.set()
        sampler.join(timeout=5)
        cpu, memory = used(int(process._handle))
        if process.returncode != 0:
            return None, errors.decode(errors="replace")[:400], samples
        text = output.decode().strip()
        outputs.append(text)
        try:
            frames, gpu_ms, checksum = text.split()
            frames, gpu_ms = int(frames), int(gpu_ms)
        except ValueError:
            return None, "unexpected output: " + text, samples
        samples.append({
            "wall_s": wall, "cpu_s": cpu, "ram_mb": memory,
            "frames": frames, "gpu_ms": gpu_ms, "checksum": int(checksum),
            "gpu_util_max": max((s[0] for s in gpu_samples), default=None),
            "gpu_util_avg": (sum(s[0] for s in gpu_samples) / len(gpu_samples)
                             if gpu_samples else None),
            "gpu_mem_max_mb": max((s[1] for s in gpu_samples), default=None),
            "gpu_samples": len(gpu_samples),
        })
    best = dict(min(samples, key=lambda s: s["gpu_ms"]))
    return best, outputs[-1], samples


def main():
    runs = int(sys.argv[1]) if len(sys.argv) > 1 else 3
    out.mkdir(parents=True, exist_ok=True)
    sys.stdout.reconfigure(encoding="utf-8")
    print("building gfx.dll and the five programs...")
    build_start = time.perf_counter()
    run_checked([cc, "-O2", "-shared", "-o", str(dll), str(sdk / "gfx.c"),
                 f"-Wl,--out-implib,{out / 'libgfx.dll.a'}",
                 "-lopengl32", "-lgdi32", "-luser32", "-lm"])
    results = {"runs": runs, "programs": {}}
    builds = [
        ("C", [cc, "-O3", "-std=c11", "-I", str(sdk), str(here / "gpu.c"),
               "-L", str(out), "-lgfx", "-o", str(out / "gpu-c.exe")], out / "gpu-c.exe"),
        ("C++", [cxx, "-O3", "-std=c++17", "-I", str(sdk), str(here / "gpu.cpp"),
                 "-L", str(out), "-lgfx", "-o", str(out / "gpu-cpp.exe")], out / "gpu-cpp.exe"),
        ("Rust", [rustc, "-C", "opt-level=3"]
         + (["-C", f"linker={rust_linker}"] if rust_linker else [])
         + ["-L", f"native={out}", str(here / "gpu.rs"), "-o", str(out / "gpu-rust.exe")],
         out / "gpu-rust.exe"),
        ("dust", [dustinc, "build", str(here / "gpu.dust"), "--sdk", str(sdk),
                  "--cc", cc, "-o", str(out / "gpu-dust.exe")], out / "gpu-dust.exe"),
    ]
    rows = []
    for label, command, exe in builds:
        start = time.perf_counter()
        run_checked(command)
        rows.append((label, [str(exe)], exe.stat().st_size, time.perf_counter() - start))
    print(f"built in {time.perf_counter() - build_start:.2f} s")
    rows.append(("Python", [python, str(here / "gpu.py")], None, None))

    print(f"\n{'':8}{'wall s':>8}{'cpu s':>8}{'RAM MB':>8}{'GPU ms':>9}{'GPU %':>8}"
          f"{'GPU MB':>8}{'build s':>9}{'exe KB':>8}")
    for label, command, size, build_time in rows:
        best, answer, samples = measure_gpu(command, runs)
        if best is None:
            print(f"{label:8}FAILED: {answer}")
            results["programs"][label] = {"error": answer}
            continue
        size_text = "" if size is None else f"{size // 1024}"
        build_text = "" if build_time is None else f"{build_time:.2f}"
        util = best["gpu_util_max"] if best["gpu_util_max"] is not None else -1
        mem = best["gpu_mem_max_mb"] if best["gpu_mem_max_mb"] is not None else -1
        print(f"{label:8}{best['wall_s']:8.2f}{best['cpu_s']:8.2f}{best['ram_mb']:8.0f}"
              f"{best['gpu_ms']:9d}{util:8.0f}{mem:8.0f}{build_text:>9}{size_text:>8}")
        best.update({"answer": answer, "exe_bytes": size, "build_s": build_time,
                     "samples": samples})
        results["programs"][label] = best
    answers = {k: v.get("answer") for k, v in results["programs"].items()}
    checksums = {v.get("checksum") for v in results["programs"].values() if "checksum" in v}
    print("checksums agree: " + str(len(checksums) == 1) + " " + str(sorted(checksums)))
    results["checksums_agree"] = len(checksums) == 1
    path = out / "gpu-results.json"
    path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"saved: {path}")


if __name__ == "__main__":
    main()
