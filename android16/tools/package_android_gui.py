#!/usr/bin/env python3
"""Package the tested A5 GUI in its own SD directory, preserving prior kits/data."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import shutil
import zipfile
from gui_stage_common import PROJECT as ANDROID, OUTPUT, GUI_REVISION, digest, inspect_gui_initramfs, require_hashes
from package_android_init import snapshot, validate_data, FACTORY_FLASH_SHA256
from package_linux import check_pe

PROJECT = ANDROID.parent
KIT_NAME = "ANDROID16_GUI_RUN"
SEEDS = Path(r"\\wsl.localhost\Ubuntu\home\unix\mk500-android16\stage2\images")
RUNTIME = ("andboot.log", "android-stage0.log", "android-gui.log", "android-return.log",
           "android-input.log", "android-kernel.log", "android-properties.log", "android-mounts.log",
           "android-logcat.log", "android-services.log", "android-activity.log", "android-input-method.log",
           "android-meminfo.log", "android-ps.log", "android-controls-start.log", "android-screen.rgb565",
           "android-keyboard.rgb565", "return-status.txt", "android-keyboard-activity-start.log",
           "android-command-timeout.log", "android-storage.log", "android-memory-stress.log",
           "android-binder.log", "android-java-system.log", "android-java-browser.log")


def source_snapshot(target):
    with zipfile.ZipFile(target, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        archive.write(ANDROID / "README.md", "android16/README.md")
        for folder in ("shared", "kernel-overlay", "loader", "bringup", "stage1", "stage2", "tools", "docs", "product"):
            for source in sorted((ANDROID / folder).rglob("*")):
                if source.is_file() and "__pycache__" not in source.parts:
                    archive.write(source, "android16/" + source.relative_to(ANDROID).as_posix())
        for name in ("image.c", "image.h"):
            archive.write(PROJECT / "loader" / name, "loader/" + name)
        for source in (ANDROID / "build/font8x8.h", OUTPUT / "bootstrap.generated.c", OUTPUT / "mk500fb-gui.c", OUTPUT / "symbol-mk500-gui.c",
                       OUTPUT / "loader/expected_kernel.h", OUTPUT / "android-images.json", OUTPUT / "source-lock.json"):
            archive.write(source, "android16/" + source.relative_to(ANDROID).as_posix())


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sd-root", type=Path)
    parser.add_argument("--hardware-test", action="store_true", help="Copy a requested hardware-test candidate without claiming its GUI controls passed")
    args = parser.parse_args()
    if args.sd_root and not args.sd_root.is_dir():
        raise RuntimeError("The removable SD root is unavailable")
    flash = digest(PROJECT / "flash.bin")
    if flash != FACTORY_FLASH_SHA256:
        raise RuntimeError("The saved factory firmware differs from its baseline")
    preserved = [PROJECT / name for name in ("MK500_RUN", "ANDROID16_RUN", "ANDROID16_INIT_RUN")]
    if args.sd_root:
        preserved += [args.sd_root / name for name in ("MK500_RUN", "ANDROID16_RUN", "ANDROID16_INIT_RUN")]
    before = {root: snapshot(root) for root in preserved}
    build = json.loads((OUTPUT / "gui-stage-build.json").read_text())
    images = json.loads((OUTPUT / "android-images.json").read_text())
    binding = json.loads((OUTPUT / "kernel-binding.json").read_text())
    loader = json.loads((OUTPUT / "loader-validation.json").read_text())
    if not build["passed"] or build["revision"] != GUI_REVISION or not loader["passed"] or build["kernel_sha256"] != binding["sha256"]:
        raise RuntimeError("A5 build and loader checks have not passed")
    if args.hardware_test != (build.get("release_type") == "hardware_test"):
        raise RuntimeError("Packaging mode does not match the recorded build type")
    if digest(OUTPUT / "kernel.zImage") != binding["sha256"]:
        raise RuntimeError("The kernel binding is stale")
    for name, expected in (("kernel.config", build["kernel_config_sha256"]), ("System.map", build["system_map_sha256"]),
                           ("loader-validation.json", build["loader_validation_sha256"]),
                           ("native-relocation-test.log", build["native_test_log_sha256"]),
                           ("enter-validation.json", build["enter_validation_sha256"]),
                           ("enter-selftest.log", build["enter_test_log_sha256"])):
        if digest(OUTPUT / name) != expected:
            raise RuntimeError(f"A tested A5 artifact changed: {name}")
    for name, key in (("browser-preferences-validation.json", "browser_preferences_validation_sha256"),
                      ("browser-preferences-selftest.log", "browser_preferences_test_log_sha256")):
        if digest(OUTPUT / name) != build[key]:
            raise RuntimeError("Browser preference regression evidence changed after recording")
    require_hashes(PROJECT, build["sources"] + build["hardware_driver_sources"])
    require_hashes(OUTPUT, build["validations"])
    for item in build["validations"]:
        tested = json.loads((OUTPUT / item["file"]).read_text())
        if (not tested["passed"] and not args.hardware_test) or tested["system_sha256"] != images["system"]["sha256"]:
            raise RuntimeError("A5 GUI validation does not match this system image")
        if tested["mode"] == "sf" and not tested.get("SDK_SurfaceFlinger_published"):
            raise RuntimeError("The hardware-test compositor startup was not observed")
        require_hashes(OUTPUT, tested["files"])
    if inspect_gui_initramfs(OUTPUT / "initramfs.cpio.gz") != build["initramfs_contents"]:
        raise RuntimeError("The hardware initramfs differs from its tested payload")
    for name, key in (("ANDROID.EXE", "loader_sha256"), ("ANDCHECK.EXE", "check_loader_sha256")):
        if digest(OUTPUT / "loader" / name) != loader[key]:
            raise RuntimeError("A tested A5 EXE changed")
    for name, item in (("system.ext2", images["system"]), ("data-seed.ext2", images["data_seed"])):
        if (SEEDS / name).stat().st_size != item["bytes"] or digest(SEEDS / name) != item["sha256"]:
            raise RuntimeError("The filesystem seed changed")
    kit = PROJECT / KIT_NAME
    targets = [kit] + ([args.sd_root / KIT_NAME] if args.sd_root else [])
    old_data, old_logs = {}, {}
    for target in targets:
        if target.is_symlink() or (target.exists() and (not target.is_dir() or target.resolve().parent != target.parent.resolve())):
            raise RuntimeError("The A5 destination resolves outside its named parent directory")
        if (target / "data.ext2").exists():
            old_data[target / "data.ext2"] = validate_data(target / "data.ext2", images["data_seed"]["bytes"])
        for name in RUNTIME:
            if (target / name).is_file():
                old_logs[target / name] = digest(target / name)
    payload = {"ANDROID.EXE": OUTPUT / "loader/ANDROID.EXE", "ANDCHECK.EXE": OUTPUT / "loader/ANDCHECK.EXE",
               "kernel.zImage": OUTPUT / "kernel.zImage", "kernel.config": OUTPUT / "kernel.config",
               "system.ext2": SEEDS / "system.ext2", "README.txt": ANDROID / "docs/REAL-DEVICE-GUI-A5.txt",
               "android-images.json": OUTPUT / "android-images.json", "gui-stage-build.json": OUTPUT / "gui-stage-build.json",
               "android-gui-validation.json": OUTPUT / "android-gui-validation.json",
               "android-sf-validation.json": OUTPUT / "android-sf-validation.json",
               "loader-validation.json": OUTPUT / "loader-validation.json", "navigation-build.json": OUTPUT / "navigation-build.json",
               "enter-validation.json": OUTPUT / "enter-validation.json", "enter-selftest.log": OUTPUT / "enter-selftest.log",
               "browser-preferences-validation.json": OUTPUT / "browser-preferences-validation.json",
               "browser-preferences-selftest.log": OUTPUT / "browser-preferences-selftest.log",
               "native-relocation-test.log": OUTPUT / "native-relocation-test.log", "source-lock.json": OUTPUT / "source-lock.json",
               "touch-calibration.txt": ANDROID / "images/linux-hardware-boot-a3-427239e8/touch-calibration.txt",
               "GPL-2.0.txt": Path(r"\\wsl.localhost\Ubuntu\home\unix\mk500-android16\gui-mk500-kernel\COPYING")}
    imports = {name: check_pe(payload[name]) for name in ("ANDROID.EXE", "ANDCHECK.EXE")}
    for target in targets:
        for name in set(payload) | {"source-snapshot.zip", "manifest.json", "data.ext2"}:
            entry = target / name
            if entry.is_symlink() or (entry.exists() and not entry.is_file()):
                raise RuntimeError(f"The A5 update target must be an ordinary file: {entry}")
    kit.mkdir(exist_ok=True)
    for name, source in payload.items():
        shutil.copyfile(source, kit / name)
    if not (kit / "data.ext2").exists():
        shutil.copyfile(SEEDS / "data-seed.ext2", kit / "data.ext2")
    source_snapshot(kit / "source-snapshot.zip")
    immutable = [{"file": name, "bytes": (kit / name).stat().st_size, "sha256": digest(kit / name)}
                 for name in sorted(set(payload) | {"source-snapshot.zip"})]
    manifest = {"revision": "Android GUI " + GUI_REVISION + (" hardware test" if args.hardware_test else ""),
                "release_type": build["release_type"], "full_GUI_validation_passed": not args.hardware_test,
                "created_utc": datetime.now(timezone.utc).isoformat(),
                "target": "Symbol MK500 / PXA270 ARMv5TE / 64 MiB / 320x240 / factory CE5 / no Wi-Fi",
                "android_version": "1.6", "android_api": 4, "kernel": binding, "launch": "ANDROID.EXE from factory CE5 on SD",
                "android_desktop_included": True, "ARMv5_GUI_and_touch_only_controls_verified": not args.hardware_test,
                "A5_real_MK500_Launcher_confirmed": True, "A5_2_real_MK500_M_and_Enter_confirmed_by_user": True,
                "A5_3_real_MK500_performance_and_Enter_hold_test_pending": True,
                "keyguard": "Disabled for this Android session by the controls service; screen held awake on this externally powered MK500",
                "framebuffer": "320x240 RGB565; CE5 LCD hardware timings retained",
                "touch": "hardware-confirmed A3 affine calibration, Android uinput; LatinIME without alphabetic hardware keyboard",
                "physical_key": "GPIO99/DKIN7 -> Linux KEY_ENTER=28 -> Android ENTER; poll 10ms, both-edge debounce 20ms, no repeat",
                "physical_Enter_hold": "Hold 5 seconds to request clean CE5 return through native input, including Android ANR",
                "performance": {"lowmemorykiller_minfree_4KiB_pages": [768,1280,1792,4096,5120,6144],
                                "window_animations": "disabled", "ordinary_input_SD_sync": False,
                                "periodic_runtime_SD_diagnostics": False, "input_trace_location": "RAM /tmp/mk500-input.log",
                                "FAT_access_time_writes": False, "SD_speed_probe": "read-only on system.ext2 at boot"},
                "M_drag": "hold at least 600ms, then move more than 16px; initial contact jump remains a tap",
                "ARMv5_M_coordinate_jump_and_Enter_both_edges_verified": not args.hardware_test,
                "GUI_test_status": build["GUI_verification_failure"] if args.hardware_test else "passed",
                "navigation": ["Back", "Home", "Menu", "Type", "Logs", "hold CE5 for clean shutdown"], "input_method": "LatinIME",
                "Browser_first_run": "At boot initialize only login_initialized in Browser preferences; SDK GoogleLoginService unavailable; retain other preferences",
                "RAM": {"installed_MiB": 64, "Linux_MiB": 62, "LCD_reserved_MiB": 2, "whole_SD_images_loaded": False},
                "storage": {"SD": "existing FAT; no repartitioning", "system": images["system"], "data": images["data_seed"],
                            "preserve_existing_data_on_updates": True},
                "internal_Flash_registered": False, "factory_firmware_changed": False, "SD_format_or_partition_changes": False,
                "mutable_runtime_logs": list(RUNTIME), "PE_imports": imports, "files": immutable}
    (kit / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    if args.sd_root:
        destination = targets[-1]
        copy_names = [item["file"] for item in immutable] + ["manifest.json"]
        # Replacing an existing ordinary file releases its old allocation.
        # Count only growth; leave existing /data and runtime logs intact.
        needed = 8 * 1024 * 1024
        for name in copy_names:
            old_size = (destination / name).stat().st_size if (destination / name).is_file() else 0
            needed += max(0, (kit / name).stat().st_size - old_size)
        if not (destination / "data.ext2").exists():
            needed += images["data_seed"]["bytes"]
        if shutil.disk_usage(args.sd_root).free < needed:
            raise RuntimeError("Insufficient SD space for the A5 update; existing data and prior kits preserved")
        destination.mkdir(exist_ok=True)
        for name in copy_names:
            shutil.copyfile(kit / name, destination / name)
        if not (destination / "data.ext2").exists():
            shutil.copyfile(SEEDS / "data-seed.ext2", destination / "data.ext2")
    for target in targets:
        require_hashes(target, immutable)
        if digest(target / "manifest.json") != digest(kit / "manifest.json"):
            raise RuntimeError("The copied A5 manifest differs")
        data = target / "data.ext2"
        if validate_data(data, images["data_seed"]["bytes"]) != old_data.get(data, images["data_seed"]["sha256"]):
            raise RuntimeError("A5 data changed during packaging")
    for path, expected in old_logs.items():
        if digest(path) != expected:
            raise RuntimeError("An existing runtime log changed")
    for root, expected in before.items():
        if snapshot(root) != expected:
            raise RuntimeError(f"A working kit changed: {root}")
    if digest(PROJECT / "flash.bin") != flash:
        raise RuntimeError("The factory firmware dump changed")
    report = {"passed": True, "revision": GUI_REVISION, "created_utc": datetime.now(timezone.utc).isoformat(), "kit": str(kit),
              "release_type": build["release_type"], "full_GUI_validation_passed": not args.hardware_test,
              "SD_kit": str(targets[-1]) if args.sd_root else None, "all_copied_files_verified": True,
              "bytes": sum(item["bytes"] for item in immutable) + images["data_seed"]["bytes"],
              "kernel_sha256": binding["sha256"], "existing_data_images_preserved": len(old_data), "runtime_logs_preserved": True,
              "CE6_A3_A4_kits_unchanged": True, "factory_flash_dump_unchanged": True,
              "SD_format_or_partition_changes": False, "A5_real_MK500_Launcher_confirmed": True,
              "A5_2_real_MK500_M_and_Enter_confirmed_by_user": True,
              "A5_3_real_MK500_performance_and_Enter_hold_test_pending": True}
    (PROJECT / "reports/mk500-android16-gui-a5-package.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
