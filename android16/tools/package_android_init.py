#!/usr/bin/env python3
"""Copy A4 into a separate SD folder; preserve factory kits, user data and logs."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import shutil
import struct
import zipfile
from init_stage_common import PROJECT as ANDROID, OUTPUT, digest, inspect_initramfs
from package_linux import check_pe

PROJECT = ANDROID.parent
KIT_NAME = "ANDROID16_INIT_RUN"
SEEDS = Path(r"\\wsl.localhost\Ubuntu\home\unix\mk500-android16\stage1\images")
FACTORY_FLASH_SHA256 = "b4d42c0cd72c8deff9b020667493bd677cacb20612a2755d4ba01f09e9a5e476"
RUNTIME = ("andboot.log", "android-stage0.log", "android-init.log", "android-properties.log", "android-kernel.log", "android-mounts.log")


def snapshot(root):
    if not root.is_dir():
        return None
    return {p.relative_to(root).as_posix(): digest(p) for p in root.rglob("*") if p.is_file()}


def validate_data(path, expected_bytes):
    if not path.is_file() or path.is_symlink() or path.stat().st_size != expected_bytes:
        raise RuntimeError(f"Existing data.ext2 has an unexpected size/type; preserving it: {path}")
    with path.open("rb") as source:
        source.seek(1024)
        header = source.read(1024)
    if header[56:58] != b"\x53\xef" or struct.unpack_from("<I", header, 96)[0] & ~2 or struct.unpack_from("<I", header, 100)[0] & ~3:
        raise RuntimeError(f"Existing data.ext2 has an unexpected ext2 header; preserving it: {path}")
    return digest(path)


def source_snapshot(kit):
    with zipfile.ZipFile(kit / "source-snapshot.zip", "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for folder in ("shared", "kernel-overlay", "loader", "bringup", "stage1", "tools", "docs", "product"):
            for source in (ANDROID / folder).rglob("*"):
                if source.is_file() and "__pycache__" not in source.parts:
                    archive.write(source, "android16/" + source.relative_to(ANDROID).as_posix())
        for name in ("image.c", "image.h", "trampoline.s"):
            archive.write(PROJECT / "loader" / name, "loader/" + name)
        for source in (ANDROID / "build/font8x8.h", OUTPUT / "expected_storage.h", OUTPUT / "loader/expected_kernel.h",
                       OUTPUT / "source-lock.json", OUTPUT / "initramfs.list", OUTPUT / "android-images.json"):
            archive.write(source, "android16/" + source.relative_to(ANDROID).as_posix())


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sd-root", type=Path)
    args = parser.parse_args()
    if args.sd_root and not args.sd_root.is_dir():
        raise RuntimeError("SD root is unavailable")
    flash_before = digest(PROJECT / "flash.bin")
    if flash_before != FACTORY_FLASH_SHA256:
        raise RuntimeError("The original factory Flash dump differs from the saved baseline")
    preserved_roots = [PROJECT / "MK500_RUN", PROJECT / "ANDROID16_RUN"]
    if args.sd_root:
        preserved_roots += [args.sd_root / "MK500_RUN", args.sd_root / "ANDROID16_RUN"]
    before = {root: snapshot(root) for root in preserved_roots}
    build = json.loads((OUTPUT / "init-stage-build.json").read_text())
    images = json.loads((OUTPUT / "android-images.json").read_text())
    tested = json.loads((OUTPUT / "android-init-validation.json").read_text())
    binding = json.loads((OUTPUT / "kernel-binding.json").read_text())
    loader = json.loads((OUTPUT / "loader-validation.json").read_text())
    if not build["passed"] or not tested["passed"] or not loader["passed"]:
        raise RuntimeError("A4 build/boot/loader validation has not passed")
    if build["kernel_sha256"] != binding["sha256"] or digest(OUTPUT / "kernel.zImage") != binding["sha256"]:
        raise RuntimeError("The MK500 kernel binding is stale")
    for file, expected in (("kernel.config", build["kernel_config_sha256"]), ("System.map", build["system_map_sha256"]),
        ("android-init-validation.json", build["init_stage_validation_sha256"]),
        ("loader-validation.json", build["loader_validation_sha256"]),
        ("native-relocation-test.log", build["native_test_log_sha256"]),
        ("loader/ANDROID.EXE", loader["loader_sha256"]), ("loader/ANDCHECK.EXE", loader["check_loader_sha256"])):
        if digest(OUTPUT / file) != expected:
            raise RuntimeError(f"A tested A4 artifact changed: {file}")
    if inspect_initramfs(OUTPUT / "initramfs.cpio.gz") != build["initramfs_contents"]:
        raise RuntimeError("The MK500 initramfs differs from the tested userspace")
    if tested["system_sha256"] != images["system"]["sha256"] or tested["data_seed_sha256"] != images["data_seed"]["sha256"]:
        raise RuntimeError("Filesystem images differ from the init boot tests")
    for item in build["sources"] + build["hardware_driver_sources"]:
        if digest(PROJECT / item["file"]) != item["sha256"]:
            raise RuntimeError(f"An A4 build source changed: {item['file']}")
    for boot in tested["boots"]:
        for item in boot["logs"]:
            if digest(OUTPUT / item["file"]) != item["sha256"]:
                raise RuntimeError("The saved init boot evidence changed")
    for name, expected in (("system.ext2", images["system"]), ("data-seed.ext2", images["data_seed"])):
        source = SEEDS / name
        if source.stat().st_size != expected["bytes"] or digest(source) != expected["sha256"]:
            raise RuntimeError(f"Filesystem seed changed: {name}")
    kit = PROJECT / KIT_NAME
    targets = [kit]
    if args.sd_root:
        targets.append(args.sd_root / KIT_NAME)
    data_before, logs_before = {}, {}
    for target in targets:
        if (target / "data.ext2").exists():
            data_before[target / "data.ext2"] = validate_data(target / "data.ext2", images["data_seed"]["bytes"])
        for name in RUNTIME:
            if (target / name).is_file():
                logs_before[target / name] = digest(target / name)
    payload = {"ANDROID.EXE": OUTPUT / "loader/ANDROID.EXE", "ANDCHECK.EXE": OUTPUT / "loader/ANDCHECK.EXE",
        "kernel.zImage": OUTPUT / "kernel.zImage", "system.ext2": SEEDS / "system.ext2",
        "kernel.config": OUTPUT / "kernel.config", "README.txt": ANDROID / "docs/REAL-DEVICE-INIT-A4.txt",
        "android-images.json": OUTPUT / "android-images.json", "android-init-validation.json": OUTPUT / "android-init-validation.json",
        "init-stage-build.json": OUTPUT / "init-stage-build.json", "loader-validation.json": OUTPUT / "loader-validation.json",
        "native-relocation-test.log": OUTPUT / "native-relocation-test.log", "source-lock.json": OUTPUT / "source-lock.json",
        "touch-calibration.txt": ANDROID / "images/linux-hardware-boot-a3-427239e8/touch-calibration.txt",
        "GPL-2.0.txt": Path(r"\\wsl.localhost\Ubuntu\home\unix\mk500-android16\init-mk500-kernel\COPYING")}
    imports = {name: check_pe(payload[name]) for name in ("ANDROID.EXE", "ANDCHECK.EXE")}
    if args.sd_root:
        needed = sum(source.stat().st_size for source in payload.values())
        if not (targets[-1] / "data.ext2").exists():
            needed += images["data_seed"]["bytes"]
        if shutil.disk_usage(args.sd_root).free < needed + 4 * 1024 * 1024:
            raise RuntimeError("Insufficient free space on SD for the separate A4 folder")
    kit.mkdir(exist_ok=True)
    for name, source in payload.items():
        shutil.copyfile(source, kit / name)
    if not (kit / "data.ext2").exists():
        shutil.copyfile(SEEDS / "data-seed.ext2", kit / "data.ext2")
    source_snapshot(kit)
    immutable = [{"file": p.name, "bytes": p.stat().st_size, "sha256": digest(p)}
                 for p in sorted(kit.iterdir()) if p.is_file() and p.name in set(payload) | {"source-snapshot.zip"}]
    manifest = {"revision": "Android init A4", "target": "Symbol MK500 / factory CE5 / PXA270 ARMv5TE / 64 MiB RAM / 320x240 / no Wi-Fi",
        "created_utc": datetime.now(timezone.utc).isoformat(), "kernel": binding,
        "launch": "ANDROID.EXE from factory CE5 on removable SD", "android_version": "1.6", "android_api": 4,
        "android_init_PID1_verified_in_ARMv5_QEMU": True, "getprop_from_SD_verified_in_ARMv5_QEMU": True,
        "data_persistence_verified_in_ARMv5_QEMU": True, "A4_real_hardware_test_pending": True,
        "A3_hardware_drivers_unchanged": True, "android_desktop_included": False,
        "internal_Flash_registered": False, "sd_format_or_partition_changes": False, "factory_firmware_changed": False,
        "RAM": {"installed_MiB": 64, "Linux_MiB": 62, "LCD_reserved_MiB": 2, "whole_SD_images_copied_to_RAM": False},
        "storage": {"SD": "existing FAT", "system": {"file": "system.ext2", "bytes": images["system"]["bytes"], "filesystem": "ext2", "mount": "read-only"},
                    "data": {"file": "data.ext2", "bytes": images["data_seed"]["bytes"], "filesystem": "ext2", "mount": "read-write",
                             "mutable": True, "initial_seed_sha256": images["data_seed"]["sha256"], "preserve_when_updating": True}},
        "touch": {"calibration": "verified A3 coefficients from this MK500", "buttons": ["Save logs", "CE5 reset"], "keyboard_required": False},
        "validation": {"ARMv5_init_boots": 2, "data_counter": "1 -> 2", "system_image_unchanged": True, "ext2_checks_passed": True,
                       "native_relocation_cases": 102, "compiled_ARM_mover": True, "MK500_full_hardware_boot_emulated": False},
        "mutable_runtime_logs": list(RUNTIME), "PE_imports": imports, "files": immutable}
    (kit / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    if args.sd_root:
        target = targets[-1]
        target.mkdir(exist_ok=True)
        for name in [item["file"] for item in immutable] + ["manifest.json"]:
            shutil.copyfile(kit / name, target / name)
        if not (target / "data.ext2").exists():
            shutil.copyfile(SEEDS / "data-seed.ext2", target / "data.ext2")
    for target in targets:
        for item in immutable:
            if digest(target / item["file"]) != item["sha256"]:
                raise RuntimeError(f"A4 copy verification failed: {target / item['file']}")
        if digest(target / "manifest.json") != digest(kit / "manifest.json"):
            raise RuntimeError("The copied A4 manifest differs")
        data = target / "data.ext2"
        expected = data_before.get(data, images["data_seed"]["sha256"])
        if validate_data(data, images["data_seed"]["bytes"]) != expected:
            raise RuntimeError("A data image changed during packaging")
    for path, previous in logs_before.items():
        if digest(path) != previous:
            raise RuntimeError("An existing A4 runtime log changed during packaging")
    for root, previous in before.items():
        if snapshot(root) != previous:
            raise RuntimeError(f"A working CE6/A3 kit changed during packaging: {root}")
    if digest(PROJECT / "flash.bin") != flash_before:
        raise RuntimeError("The original factory Flash dump changed")
    report = {"passed": True, "revision": "A4", "created_utc": datetime.now(timezone.utc).isoformat(),
        "kit": str(kit), "SD_kit": str(targets[-1]) if args.sd_root else None,
        "total_bytes": sum(p["bytes"] for p in immutable) + images["data_seed"]["bytes"] + (kit / "manifest.json").stat().st_size,
        "kernel_sha256": binding["sha256"], "all_copied_files_verified": True,
        "existing_data_images_preserved": len(data_before), "runtime_logs_preserved": True,
        "factory_flash_dump_unchanged": True, "CE6_and_A3_kits_unchanged": True,
        "sd_format_or_partition_changes": False, "android_init_test_ready": True,
        "android_desktop_ready": False, "A4_real_hardware_test_pending": True}
    (PROJECT / "reports/mk500-android16-init-a4-package.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
