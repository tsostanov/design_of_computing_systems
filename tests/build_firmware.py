"""Cross-compile a selected lab without changing the IDE's active configuration."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import argparse
import os
import shutil
import subprocess

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("lab", type=int, choices=(2, 3, 4))
args = parser.parse_args()
compiler = os.environ.get("ARM_GCC") or shutil.which("arm-none-eabi-gcc")
if not compiler:
    plugins = Path("C:/ST")
    matches = sorted(plugins.glob("STM32CubeIDE*/STM32CubeIDE/plugins/*gnu-tools*/tools/bin/arm-none-eabi-gcc.exe"))
    compiler = str(matches[-1]) if matches else None
if not compiler:
    raise SystemExit("Set ARM_GCC to arm-none-eabi-gcc or add it to PATH")
compiler = str(Path(compiler).resolve())
out = root / f"tmp/firmware/lab{args.lab}"
out.mkdir(parents=True, exist_ok=True)
includes = ("Core/Inc", "Drivers/STM32F4xx_HAL_Driver/Inc",
            "Drivers/STM32F4xx_HAL_Driver/Inc/Legacy", "Drivers/CMSIS/Include",
            "Drivers/CMSIS/Device/ST/STM32F4xx/Include",
            "Middlewares/FreeRTOS/include", "Middlewares/FreeRTOS/portable/GCC/ARM_CM4F")
flags = ["-mcpu=cortex-m4", "-mthumb", "-mfpu=fpv4-sp-d16", "-mfloat-abi=hard",
         "-std=gnu11", "-O0", "-g3", "-ffunction-sections", "-fdata-sections", "-Wall",
         "-DSTM32F427xx", "-DUSE_HAL_DRIVER", f"-DLAB_NUMBER={args.lab}",
         "--specs=nano.specs", *(f"-I{root / p}" for p in includes)]
sources = sorted((root / "Core/Src").glob("*.c"))
sources += sorted((root / "Drivers/STM32F4xx_HAL_Driver/Src").glob("*.c"))
sources += sorted((root / "Middlewares/FreeRTOS").glob("*.c"))
sources += [root / "Middlewares/FreeRTOS/portable/GCC/ARM_CM4F/port.c"]
sources += sorted((root / "Core/Startup").glob("*.s"))


def compile_source(source):
    obj = out / (str(source.relative_to(root)).replace("/", "_").replace("\\", "_") + ".o")
    result = subprocess.run([compiler, *flags, "-c", str(source), "-o", str(obj)],
                            capture_output=True, text=True)
    if result.returncode or result.stderr:
        print(result.stdout + result.stderr, end="")
    result.check_returncode()
    return obj


with ThreadPoolExecutor(max_workers=min(os.cpu_count() or 1, 8)) as pool:
    objects = list(pool.map(compile_source, sources))
elf = out / f"lab{args.lab}.elf"
subprocess.run([compiler, "-mcpu=cortex-m4", "-mthumb", "-mfpu=fpv4-sp-d16",
                "-mfloat-abi=hard", *map(str, objects), "-o", str(elf),
                f"-T{root / 'STM32F427VITX_FLASH.ld'}", "--specs=nano.specs",
                "--specs=nosys.specs", "-static", "-Wl,--gc-sections",
                f"-Wl,-Map={out / f'lab{args.lab}.map'}",
                "-Wl,--start-group", "-lc", "-lm", "-Wl,--end-group"], check=True)
size = Path(compiler).with_name("arm-none-eabi-size" + Path(compiler).suffix)
subprocess.run([str(size), str(elf)], check=True)
print(f"PASS ARM firmware lab {args.lab}: {elf}")
