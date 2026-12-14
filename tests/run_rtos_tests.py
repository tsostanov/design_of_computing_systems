"""Run the lab 4 application tasks on host fibers with fake FreeRTOS/HAL APIs.

This checks task logic and rendering; hardware timing and ARM context switching
must still be tested on the board. Windows fibers or POSIX ucontext are used.
"""
from pathlib import Path
import os
import shutil
import subprocess

root = Path(__file__).resolve().parents[1]
os.chdir(root)
compiler = os.environ.get("CC") or shutil.which("gcc")
if not compiler:
    fallback = Path("C:/msys64/ucrt64/bin/gcc.exe")
    compiler = str(fallback) if fallback.exists() else None
if not compiler:
    raise SystemExit("Install GCC or set CC to its executable")
os.environ["PATH"] = str(Path(compiler).parent) + os.pathsep + os.environ["PATH"]
output = root / "tmp/tests"
output.mkdir(parents=True, exist_ok=True)
exe = output / ("test_level_rtos.exe" if os.name == "nt" else "test_level_rtos")
modules = ("level_model", "level_protocol", "level_sensor", "level_display",
           "level_graphics", "level_app", "level_rtos", "uart_driver", "ring_buffer")
subprocess.run([
    compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-DLAB_NUMBER=4",
    "-Itests/rtos_stubs", "-Itests/stubs", "-Itests", "-ICore/Inc",
    "tests/test_level_rtos.c", "tests/fake_hal.c",
    *(f"Core/Src/{name}.c" for name in modules), "-lm", "-o", str(exe),
], check=True)
subprocess.run([str(exe)], check=True)
