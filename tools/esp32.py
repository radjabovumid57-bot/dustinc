"""Builds ESP32-S3 firmware from a .dust file. It never flashes the board.

    python tools/esp32.py examples/esp32s3/blink.dust

Run it in a shell where ESP-IDF is activated (IDF_PATH is set)."""
import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SDK = ROOT / "sdk" / "esp32"

PROJECT = """cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(dust_app)
"""
COMPONENT = """idf_component_register(SRCS "app.c" "dust_hal.c" INCLUDE_DIRS "."
    REQUIRES esp_driver_gpio esp_driver_uart esp_driver_i2c esp_driver_spi esp_timer)
"""
# ESP32-S3 N16R8: 16 MB flash, 8 MB octal PSRAM.
CONFIG = """CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192
"""


def write(path, text):
    """Leaves an unchanged file alone, so that nothing is rebuilt for it."""
    if not path.exists() or path.read_text(encoding="utf-8") != text:
        path.write_text(text, encoding="utf-8")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    source = pathlib.Path(sys.argv[1]).resolve()
    idf = os.environ.get("IDF_PATH")
    if not idf:
        sys.exit("error: activate ESP-IDF first (IDF_PATH is not set)")
    dustinc = ROOT / "build" / "Release" / "dustinc.exe"
    if not dustinc.exists():
        dustinc = ROOT / "build" / "dustinc"

    project = ROOT / "build" / "esp32" / source.stem
    component = project / "main"
    component.mkdir(parents=True, exist_ok=True)
    generated = component / "app.c.new"
    if subprocess.run([str(dustinc), "emit-c", str(source), "--sdk", str(SDK),
                       "-o", str(generated)]).returncode != 0:
        sys.exit(1)
    write(component / "app.c", generated.read_text(encoding="utf-8"))
    generated.unlink()
    for name in ("dust_hal.c", "dust_hal.h"):
        write(component / name, (SDK / name).read_text(encoding="utf-8"))
    write(project / "CMakeLists.txt", PROJECT)
    write(component / "CMakeLists.txt", COMPONENT)
    write(project / "sdkconfig.defaults", CONFIG)

    python = shutil.which("python")
    venv = os.environ.get("IDF_PYTHON_ENV_PATH")
    if venv:
        python = str(pathlib.Path(venv) / ("Scripts/python.exe" if os.name == "nt" else "bin/python"))
    command = [python, str(pathlib.Path(idf) / "tools" / "idf.py"), "-C", str(project)]
    if not (project / "sdkconfig").exists():
        command += ["set-target", "esp32s3"]
    code = subprocess.run(command + ["build"]).returncode
    if code == 0:
        print(f"\nFirmware built in {project}")
        print(f"To flash it yourself: idf.py -C \"{project}\" -p COM<n> flash monitor")
    sys.exit(code)


if __name__ == "__main__":
    main()
