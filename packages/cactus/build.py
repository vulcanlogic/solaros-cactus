#!/usr/bin/env python3
"""Build the Cactus provider with SolarOS's SDK and private PIC math runtime."""
import argparse
from dataclasses import replace
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--firmware-project", type=Path, default=HERE.parents[2] / "solar_os")
    parser.add_argument("--target", choices=["esp32p4", "esp32s3", "esp32s31"], default="esp32p4")
    parser.add_argument("--output", type=Path, default=HERE.parent.parent / ".pio/modules/cactus")
    parser.add_argument("--cc", type=Path)
    args = parser.parse_args()
    sys.path.insert(0, str(args.firmware_project.resolve() / "scripts"))
    from build_native_component import load_spec, build
    spec = load_spec(HERE / "module.toml", args.target)
    if args.target in ("esp32p4", "esp32s31"):
        from build_riscv_module_runtime import runtime_directory
        compiler = args.cc or shutil.which("riscv32-esp-elf-gcc") or (
            Path.home() / ".platformio/packages/toolchain-riscv32-esp/bin/riscv32-esp-elf-gcc")
        runtime = runtime_directory(compiler)
        spec = replace(spec, archives=tuple(runtime / name for name in ("libm.a", "libsoftfp.a")),
                       defines=(*spec.defines, "SOLAROS_CACTUS_PIE_V2=1"))
    else:
        compiler = args.cc or shutil.which("xtensa-esp32s3-elf-gcc") or (
            Path.home() / ".platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-gcc")
        math = Path(subprocess.check_output([str(compiler), "-print-file-name=libm.a"], text=True).strip())
        spec = replace(spec, archives=(math,), defines=(*spec.defines, "SOLAROS_CACTUS_PIE_V1=1"))
    build(spec, args.output, compiler, builtin=False, external=True)


if __name__ == "__main__":
    main()
