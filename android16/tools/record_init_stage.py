#!/usr/bin/env python3
"""Bind A4 boot-test evidence to the exact MK500 kernel and unchanged A3 drivers."""
from datetime import datetime, timezone
import hashlib
import json
import re
import zipfile
from pathlib import Path
from init_stage_common import PROJECT, OUTPUT, digest, inspect_initramfs

WORK = Path("/home/unix/mk500-android16")
STAGE = WORK / "stage1/build"
KERNEL = WORK / "init-mk500-kernel"
COMMIT = "4bb8fa001050e579d1f0aedd2de8723a23426fe8"


def main():
    images = json.loads((OUTPUT / "android-images.json").read_text())
    tested = json.loads((OUTPUT / "android-init-validation.json").read_text())
    kernel = OUTPUT / "kernel.zImage"
    binding = json.loads((OUTPUT / "kernel-binding.json").read_text())
    if digest(kernel) != binding["sha256"] or digest(KERNEL / "arch/arm/boot/zImage") != binding["sha256"]:
        raise RuntimeError("The bound MK500 kernel differs from the built kernel")
    for file in ("kernel.config", "System.map"):
        source = KERNEL / (".config" if file == "kernel.config" else file)
        if digest(source) != digest(OUTPUT / file):
            raise RuntimeError(f"The packaged MK500 kernel build differs: {file}")
    contents = inspect_initramfs(OUTPUT / "initramfs.cpio.gz")
    if not tested["passed"] or tested["initramfs_contents"] != contents:
        raise RuntimeError("The tested and MK500 initramfs payloads differ")
    if digest(OUTPUT / "validation/kernel.zImage") != tested["validation_kernel_sha256"]:
        raise RuntimeError("The validation kernel changed after the two boot tests")
    if digest(OUTPUT / "validation/kernel.config") != tested["validation_config_sha256"]:
        raise RuntimeError("The validation configuration changed")
    for boot in tested["boots"]:
        for item in boot["logs"]:
            if digest(OUTPUT / item["file"]) != item["sha256"]:
                raise RuntimeError("The saved Android init boot evidence changed")
    if images["system"]["sha256"] != tested["system_sha256"] or images["data_seed"]["sha256"] != tested["data_seed_sha256"]:
        raise RuntimeError("The SD image seeds differ from the two boot tests")
    if contents["sbin/android-init"] != images["init"]["sha256"]:
        raise RuntimeError("The embedded PID1 is not the SDK Android init")
    config = (OUTPUT / "kernel.config").read_text()
    if 'CONFIG_LOCALVERSION="-mk500-init-a4"' not in config:
        raise RuntimeError("Expected the MK500 A4 configuration")
    for symbol in ("MACH_SYMBOL_MK500", "CPU_XSCALE", "AEABI", "FB_MK500", "TOUCHSCREEN_MK500",
                   "MMC_PXA", "BLK_DEV_LOOP", "EXT2_FS", "VFAT_FS", "UNIX98_PTYS", "TMPFS",
                   "ASHMEM", "ANDROID_BINDER_IPC"):
        if f"CONFIG_{symbol}=y\n" not in config:
            raise RuntimeError(f"Required kernel feature is missing: {symbol}")
    for symbol in ("MTD", "DEVMEM", "DEVKMEM", "MODULES", "KEXEC", "SUSPEND", "USB_SUPPORT", "SOUND"):
        if f"# CONFIG_{symbol} is not set\n" not in config:
            raise RuntimeError(f"Unexpected hardware or storage feature enabled: {symbol}")
    end = int(re.search(r"^([0-9a-fA-F]+) B _end$", (OUTPUT / "System.map").read_text(), re.M)[1], 16)
    if end >= 0xc1000000:
        raise RuntimeError("The decompressed kernel reaches CE5 loader control memory")
    sources = []
    for source, copied in ((PROJECT / "stage1/bootstrap.c", STAGE / "bootstrap.c"),
        (PROJECT / "bringup/calibration.c", STAGE / "calibration.c"),
        (PROJECT / "bringup/calibration.h", STAGE / "calibration.h"),
        (PROJECT / "bringup/start.S", STAGE / "start.S"),
        (PROJECT.parent / "loader/image.c", STAGE / "image.c"),
        (PROJECT.parent / "loader/image.h", STAGE / "image.h"),
        (PROJECT / "build/font8x8.h", STAGE / "font8x8.h"),
        (OUTPUT / "expected_storage.h", STAGE / "expected_storage.h")):
        if digest(source) != digest(copied):
            raise RuntimeError(f"The bootstrap compiled a different source: {source}")
        sources.append({"file": str(source.relative_to(PROJECT.parent)), "sha256": digest(source)})
    for source in (PROJECT / "bringup/include").rglob("*"):
        if source.is_file():
            copied = STAGE / "include" / source.relative_to(PROJECT / "bringup/include")
            if digest(source) != digest(copied):
                raise RuntimeError("The bootstrap compiled a different syscall compatibility header")
            sources.append({"file": str(source.relative_to(PROJECT.parent)), "sha256": digest(source)})
    drivers = []
    baseline = PROJECT / "images/linux-hardware-boot-a3-427239e8/source-snapshot.zip"
    with zipfile.ZipFile(baseline) as archive:
        for source in sorted((PROJECT / "kernel-overlay").rglob("*")):
            if not source.is_file():
                continue
            relative = source.relative_to(PROJECT / "kernel-overlay")
            previous = archive.read("android16/kernel-overlay/" + relative.as_posix())
            if source.read_bytes() != previous or source.read_bytes() != (KERNEL / relative).read_bytes():
                raise RuntimeError(f"An A3 hardware driver changed: {relative}")
            drivers.append({"file": str(source.relative_to(PROJECT.parent)), "sha256": digest(source)})
    native = (OUTPUT / "native-relocation-test.log").read_text(encoding="utf-8-sig")
    if "PASS: 102 relocation simulations;" not in native:
        raise RuntimeError("The 102 native relocation simulations did not pass")
    loader = json.loads((OUTPUT / "loader-validation.json").read_text())
    if not loader["passed"] or loader["kernel_sha256"] != binding["sha256"]:
        raise RuntimeError("The compiled ARM loader validation is stale")
    for file, key in (("ANDROID.EXE", "loader_sha256"), ("ANDCHECK.EXE", "check_loader_sha256")):
        if digest(OUTPUT / "loader" / file) != loader[key]:
            raise RuntimeError("The tested loader executable changed")
    report = {"passed": True, "revision": "A4", "created_utc": datetime.now(timezone.utc).isoformat(),
              "kernel_commit": COMMIT, "kernel_sha256": binding["sha256"],
              "kernel_config_sha256": digest(OUTPUT / "kernel.config"),
              "system_map_sha256": digest(OUTPUT / "System.map"), "kernel_end_VA": f"{end:08X}",
              "initramfs_contents": contents, "sources": sources, "hardware_driver_sources": drivers,
              "A3_hardware_drivers_unchanged": True, "init_stage_validation_sha256": digest(OUTPUT / "android-init-validation.json"),
              "native_relocation_cases": 102, "native_test_log_sha256": digest(OUTPUT / "native-relocation-test.log"),
              "compiled_ARM_mover_verified": True, "loader_validation_sha256": digest(OUTPUT / "loader-validation.json"),
              "android_desktop_included": False, "A4_real_MK500_hardware_test_pending": True,
              "system_image_RAM_copy": False, "data_image_RAM_copy": False, "internal_Flash_registered": False}
    (OUTPUT / "init-stage-build.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({k: v for k, v in report.items() if k not in ("sources", "hardware_driver_sources", "initramfs_contents")}, indent=2), flush=True)


if __name__ == "__main__":
    main()
