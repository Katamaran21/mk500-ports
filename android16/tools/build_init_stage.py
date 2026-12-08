#!/usr/bin/env python3
"""Build the A4 initramfs and isolated kernels on WSL ext4; leave A3 intact."""
import argparse
import hashlib
import json
import re
import shutil
import struct
import subprocess
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
WORK = Path("/home/unix/mk500-android16")
STAGE = WORK / "stage1"
BUILD = STAGE / "build"
OUTPUT = PROJECT / "build/init-a4"
TOOLCHAIN = WORK / "toolchains/arm-eabi-4.4.0/bin/arm-eabi-"
COMMIT = "4bb8fa001050e579d1f0aedd2de8723a23426fe8"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(args, log):
    with log.open("w") as output:
        result = subprocess.run([str(v) for v in args], stdout=output, stderr=subprocess.STDOUT)
    if result.returncode:
        print(log.read_text(errors="replace")[-9000:], flush=True)
        raise RuntimeError(f"Command failed ({result.returncode}); see {log}")


def compile_bootstrap():
    BUILD.mkdir(parents=True, exist_ok=True)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    images = json.loads((OUTPUT / "android-images.json").read_text())
    stock_init = STAGE / "stock-ramdisk/init"
    if digest(stock_init) != images["init"]["sha256"]:
        raise RuntimeError("The SDK Android init differs from the extracted source")
    for source in (PROJECT / "stage1/bootstrap.c", PROJECT / "bringup/calibration.c",
                   PROJECT / "bringup/calibration.h", PROJECT / "bringup/start.S",
                   PROJECT / "build/font8x8.h", PROJECT.parent / "loader/image.c",
                   PROJECT.parent / "loader/image.h"):
        shutil.copyfile(source, BUILD / source.name)
    shutil.copytree(PROJECT / "bringup/include", BUILD / "include", dirs_exist_ok=True)
    expected = ("/* Generated from the extracted Android 1.6 SDK images. */\n"
                f'#define MK500_SYSTEM_IMAGE_BYTES {images["system"]["bytes"]}u\n'
                f'#define MK500_DATA_IMAGE_BYTES {images["data_seed"]["bytes"]}u\n'
                'static const unsigned char mk500AndroidInitSha256[32] = {' +
                ",".join(f"0x{x:02x}" for x in bytes.fromhex(images["init"]["sha256"])) + "};\n")
    (BUILD / "expected_storage.h").write_text(expected)
    shutil.copyfile(BUILD / "expected_storage.h", OUTPUT / "expected_storage.h")
    compiler = str(TOOLCHAIN) + "gcc"
    args = [compiler, "-mcpu=xscale", "-marm", "-mfloat-abi=soft", "-Os", "-fomit-frame-pointer",
            "-fno-builtin", "-ffreestanding", "-ffunction-sections", "-fdata-sections",
            "-static", "-nostdlib", "-Wall", "-Wextra", "-Werror", f"-I{BUILD / 'include'}",
            f"-I{WORK / 'headers/include'}", f"-I{BUILD}", BUILD / "bootstrap.c",
            BUILD / "calibration.c", BUILD / "image.c", BUILD / "start.S",
            "-Wl,-e,_start", "-Wl,--build-id=none", "-Wl,--gc-sections", "-lgcc",
            "-o", BUILD / "mk500-stage0"]
    run(args, OUTPUT / "bootstrap-build.log")
    data = (BUILD / "mk500-stage0").read_bytes()
    if data[:7] != b"\x7fELF\x01\x01\x01" or struct.unpack_from("<H", data, 18)[0] != 40:
        raise RuntimeError("Bootstrap is not little-endian ELF32 ARM")
    headers, size, count = struct.unpack_from("<I", data, 28)[0], struct.unpack_from("<H", data, 42)[0], struct.unpack_from("<H", data, 44)[0]
    if any(struct.unpack_from("<I", data, headers + i * size)[0] == 3 for i in range(count)):
        raise RuntimeError("The freestanding bootstrap must not need a dynamic linker")
    shutil.copyfile(BUILD / "mk500-stage0", OUTPUT / "mk500-stage0")
    shutil.copyfile(stock_init, OUTPUT / "android-init")
    entries = [f"dir {p} {mode} 0 0" for p, mode in (
        ("/dev", "0755"), ("/dev/input", "0755"), ("/dev/pts", "0755"),
        ("/proc", "0555"), ("/sys", "0555"), ("/sd", "0755"),
        ("/system", "0755"), ("/data", "0755"), ("/sbin", "0755"),
        ("/tmp", "01777"), ("/cache", "0755"))]
    for path, typ, major, minor in (
        ("console", "c", 5, 1), ("null", "c", 1, 3), ("zero", "c", 1, 5),
        ("tty0", "c", 4, 0), ("fb0", "c", 29, 0),
        ("input/event0", "c", 13, 64), ("input/event1", "c", 13, 65),
        ("loop0", "b", 7, 0), ("loop1", "b", 7, 1),
        ("mmcblk0", "b", 179, 0), ("mmcblk0p1", "b", 179, 1)):
        entries.append(f"nod /dev/{path} 0600 0 0 {typ} {major} {minor}")
    entries += [f"file /init {BUILD / 'mk500-stage0'} 0755 0 0",
                f"file /sbin/mk500-stage0 {BUILD / 'mk500-stage0'} 0755 0 0",
                f"file /sbin/android-init {stock_init} 0755 0 0"]
    for name in ("init.rc", "init.mk500.rc", "default.prop"):
        shutil.copyfile(PROJECT / "stage1" / name, BUILD / name)
        entries.append(f"file /{name} {BUILD / name} 0644 0 0")
    (BUILD / "initramfs.list").write_text("\n".join(entries) + "\n")
    shutil.copyfile(BUILD / "initramfs.list", OUTPUT / "initramfs.list")
    print(json.dumps({"bootstrap_bytes": len(data), "bootstrap_sha256": digest(BUILD / "mk500-stage0"),
                      "android_init_sha256": digest(stock_init)}), flush=True)


def merge_config(files):
    config = {}
    for path in files:
        for line in path.read_text().splitlines():
            if re.match(r"CONFIG_[A-Z0-9_]+=", line):
                config[line.split("=", 1)[0]] = line
    config["CONFIG_INITRAMFS_SOURCE"] = f'CONFIG_INITRAMFS_SOURCE="{BUILD / "initramfs.list"}"'
    return "\n".join(config.values()) + "\n"


def kernel(profile, jobs):
    tree = WORK / ("init-validation-kernel" if profile == "validation" else "init-mk500-kernel")
    if not tree.exists():
        run(["git", "-C", WORK / "kernel", "worktree", "add", "--detach", tree, COMMIT],
            OUTPUT / f"{profile}-worktree.log")
    actual = subprocess.check_output(["git", "-C", str(tree), "rev-parse", "HEAD"], text=True).strip()
    if actual != COMMIT:
        raise RuntimeError(f"Wrong kernel tree commit: {actual}")
    if profile == "mk500":
        run(["python3", PROJECT / "tools/prepare_kernel.py", "--kernel", tree, "--project", PROJECT,
             "--build-dir", OUTPUT], OUTPUT / "mk500-prepare.log")
        configs = [PROJECT / "product/mk500-bringup.config", PROJECT / "product/mk500-init.config"]
    else:
        text = (tree / "Makefile").read_text()
        if "MK500_HOST_COMPAT" not in text:
            (tree / "Makefile").write_text(text.replace("KBUILD_CPPFLAGS :=", "# MK500_HOST_COMPAT\nHOSTCFLAGS += -fcommon\nKBUILD_CPPFLAGS :=", 1))
        perl = tree / "kernel/timeconst.pl"
        perl.write_text(perl.read_text().replace("defined(@val)", "@val"))
        configs = [PROJECT / "product/init-validation.config"]
    config = BUILD / f"{profile}.config"
    config.write_text(merge_config(configs))
    common = ["make", "-C", tree, "ARCH=arm", f"CROSS_COMPILE={TOOLCHAIN}"]
    run(common + [f"KCONFIG_ALLCONFIG={config}", "allnoconfig"], OUTPUT / f"{profile}-config.log")
    actual_config = (tree / ".config").read_text()
    required = ["AEABI", "BLK_DEV_INITRD", "BLK_DEV_LOOP", "EXT2_FS", "VFAT_FS", "MMC_BLOCK", "UNIX", "TMPFS", "UNIX98_PTYS"]
    required += ["MACH_SYMBOL_MK500", "CPU_XSCALE", "FB_MK500", "TOUCHSCREEN_MK500", "MMC_PXA"] if profile == "mk500" else ["ARCH_VERSATILE_PB", "CPU_ARM926T", "MMC_ARMMMCI", "SERIAL_AMBA_PL011_CONSOLE"]
    for symbol in required:
        if f"CONFIG_{symbol}=y\n" not in actual_config:
            raise RuntimeError(f"Kernel config did not enable {symbol}; see {OUTPUT / (profile + '-config.log')}")
    run(common + [f"-j{jobs}", "zImage"], OUTPUT / f"{profile}-kernel-build.log")
    target = OUTPUT if profile == "mk500" else OUTPUT / "validation"
    target.mkdir(parents=True, exist_ok=True)
    for source, name in ((tree / "arch/arm/boot/zImage", "kernel.zImage"),
                         (tree / ".config", "kernel.config"), (tree / "System.map", "System.map"),
                         (tree / "usr/initramfs_data.cpio.gz", "initramfs.cpio.gz")):
        shutil.copyfile(source, target / name)
    print(json.dumps({"profile": profile, "kernel_bytes": (target / "kernel.zImage").stat().st_size,
                      "kernel_sha256": digest(target / "kernel.zImage"), "tree": str(tree)}), flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile", choices=("bootstrap", "validation", "mk500"), required=True)
    parser.add_argument("--jobs", type=int, default=6)
    args = parser.parse_args()
    if not 1 <= args.jobs <= 12:
        raise RuntimeError("Use 1 to 12 build jobs")
    if args.profile == "bootstrap":
        compile_bootstrap()
    else:
        if not (BUILD / "mk500-stage0").is_file():
            raise RuntimeError("Compile --profile bootstrap first")
        kernel(args.profile, args.jobs)


if __name__ == "__main__":
    main()
