#!/usr/bin/env python3
"""Bind the actual GUI/input boot evidence and loader tests to the MK500 image."""
from datetime import datetime, timezone
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import zipfile
from gui_stage_common import PROJECT, OUTPUT, GUI_REVISION, digest, inspect_gui_initramfs, require_hashes

WORK = Path("/home/unix/mk500-android16")
STAGE = WORK / "stage2/build"
KERNEL = WORK / "gui-mk500-kernel"
COMMIT = "4bb8fa001050e579d1f0aedd2de8723a23426fe8"


def record_hardware_sf_attempt(images, contents):
    """Record observed compositor startup without certifying its clean exit."""
    test = WORK / "stage2/tests"
    sd = test / "sd-gui-a5-sf.img"
    folder = OUTPUT / "validation/sf-hardware-test"
    folder.mkdir(exist_ok=True)
    if not sd.is_file() or sd.is_symlink():
        raise RuntimeError("The ordinary virtual SF test disk is unavailable")
    shutil.copyfile(test / "sf-serial.log", folder / "sf-serial.log")
    for name in ("android-gui.log", "android-screen.rgb565", "android-return.log"):
        if (folder / name).is_file() or name == "android-return.log":
            # Reuse the files already captured after this interrupted run.
            # A partial return log is not evidence of a clean SD unmount.
            continue
        copied = subprocess.run(["mcopy", "-o", "-i", str(sd), "::/ANDROID16_GUI_RUN/" + name, str(folder / name)],
                                capture_output=True, text=True, timeout=30)
        if copied.returncode:
            if name != "android-return.log":
                raise RuntimeError("Required partial compositor evidence is unavailable: " + copied.stdout + copied.stderr)
            (folder / "android-return.log.missing.txt").write_text(copied.stdout + copied.stderr)
    log = (folder / "android-gui.log").read_text()
    if "SurfaceFlinger_service=published" not in log:
        raise RuntimeError("The current candidate has no observed compositor startup")
    exported = test / "hardware-test-sf-system-readback.ext2"
    readback_verified = False
    try:
        subprocess.run(["mcopy", "-o", "-i", str(sd), "::/ANDROID16_GUI_RUN/system.ext2", str(exported)], check=True, timeout=20)
        if digest(exported) != images["system"]["sha256"]:
            raise RuntimeError("The partial SF observation used a different system")
        readback_verified = True
    except (subprocess.TimeoutExpired, subprocess.CalledProcessError) as error:
        (folder / "system-readback-incomplete.txt").write_text(str(error) + "\n")
    screen = (folder / "android-screen.rgb565").read_bytes()
    rendered = len(screen) == 320 * 240 * 2 and len(set(screen[i:i+2] for i in range(0, len(screen), 2))) >= 4
    report = {"passed": False, "revision": GUI_REVISION, "mode": "sf", "hardware_test_candidate_only": True,
              "created_utc": datetime.now(timezone.utc).isoformat(),
              "failure": "Compositor published; validation interrupted before verified clean SD unmount",
              "execution": "QEMU VersatilePB / ARM926 ARMv5 / 64 MiB / software framebuffer",
              "emulator_clock": "instruction count: shift=3, align=off, sleep=off",
              "SDK_SurfaceFlinger_published": True, "Android_framebuffer_rendered": rendered,
              "ext2_checks_after_clean_unmount_passed": False,
              "system_readback_verified": readback_verified,
              "system_sha256_scope": "prepared image hash checked before virtual SD creation; readback marked separately",
              "validation_kernel_sha256": digest(OUTPUT / "validation/kernel.zImage"),
              "validation_config_sha256": digest(OUTPUT / "validation/kernel.config"),
              "system_sha256": images["system"]["sha256"], "data_seed_sha256": images["data_seed"]["sha256"],
              "initramfs_contents": contents,
              "files": [{"file": str(p.relative_to(OUTPUT)), "sha256": digest(p)}
                        for p in sorted(folder.iterdir()) if p.is_file()]}
    (OUTPUT / "android-sf-validation.json").write_text(json.dumps(report, indent=2) + "\n")


def record_hardware_test_attempt(images, contents):
    """Retain an incomplete GUI attempt without certifying its controls."""
    folder = OUTPUT / "validation/gui"
    serial = (OUTPUT / "validation/gui-serial.log").read_text(errors="replace")
    log = (folder / "android-gui.log").read_text()
    if "MK500_ANDROID_GUI_TEST_PASS" in serial or "CHECK_OK: SDK Android Launcher and touch-only controls" in log:
        raise RuntimeError("Record completed GUI verification in validated mode")
    if "Android_boot_completed=1\nLauncher_resumed=1\nBoot_animation_stopped=1" not in log:
        raise RuntimeError("The hardware-test candidate has no observed Launcher boot")
    # The failed run left a closed, ordinary virtual SD file. Bind the actual
    # read-only system it used to the current candidate, rather than reusing A5.
    test = WORK / "stage2/tests"
    sd = test / "sd-gui-a5-gui.img"
    exported = test / "hardware-test-system-readback.ext2"
    if not sd.is_file() or sd.is_symlink() or not sd.resolve().is_relative_to(test.resolve()):
        raise RuntimeError("Unexpected virtual SD evidence path")
    if exported.is_symlink() or (exported.exists() and not exported.is_file()):
        raise RuntimeError("Unexpected system readback target")
    readback_verified = False
    try:
        subprocess.run(["mcopy", "-o", "-i", str(sd), "::/ANDROID16_GUI_RUN/system.ext2", str(exported)], check=True, timeout=20)
        if digest(exported) != images["system"]["sha256"]:
            raise RuntimeError("The failed GUI run used a different system image")
        readback_verified = True
    except (subprocess.TimeoutExpired, subprocess.CalledProcessError) as error:
        (folder / "system-readback-incomplete.txt").write_text(str(error) + "\n")
    report = {"passed": False, "revision": GUI_REVISION, "mode": "gui",
              "created_utc": datetime.now(timezone.utc).isoformat(),
              "failure": "Full ARMv5 GUI verification incomplete after Launcher boot; A5.3 M, Enter, app switching and performance require real-device confirmation",
              "hardware_test_candidate_only": True,
              "system_readback_verified": readback_verified,
              "system_sha256_scope": "prepared image hash checked before virtual SD creation; readback marked separately",
              "execution": "QEMU VersatilePB / ARM926 ARMv5 / 64 MiB / software framebuffer",
              "Launcher_resumed_after_boot_animation": True,
              "touch_only_HOME_BACK_MENU_confirmed": False,
              "LatinIME_shown_by_touch_confirmed": False,
              "LatinIME_activity_launched_by_touch_confirmed": False,
              "M_real_initial_coordinate_jump_confirmed": False,
              "Enter_raw_evdev_bridge_to_Android_both_edges_confirmed": False,
              "preserved_A5_data_update_verified": False,
              "Browser_login_preference_initialization_observed": "Browser_first_run_login=initialized" in log,
              "Browser_first_run_without_GoogleLoginService_verified": False,
              "emulator_clock": "host clock in archived incomplete GUI attempt",
              "validation_kernel_sha256": digest(OUTPUT / "validation/kernel.zImage"),
              "validation_config_sha256": digest(OUTPUT / "validation/kernel.config"),
              "system_sha256": images["system"]["sha256"], "data_seed_sha256": images["data_seed"]["sha256"],
              "initramfs_contents": contents,
              "files": [{"file": str(p.relative_to(OUTPUT)), "sha256": digest(p)}
                        for p in sorted(folder.iterdir()) if p.is_file()]}
    (OUTPUT / "android-gui-validation.json").write_text(json.dumps(report, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--hardware-test", action="store_true", help="Prepare an explicitly unvalidated controls build for a requested real-device test")
    args = parser.parse_args()
    images = json.loads((OUTPUT / "android-images.json").read_text())
    navigation = json.loads((OUTPUT / "navigation-build.json").read_text())
    require_hashes(PROJECT, navigation["sources"])
    if not navigation["legacy_signature_cryptographically_verified"]:
        raise RuntimeError("The Donut navigation signature was not verified")
    if digest(OUTPUT / "MK500Controls.apk") != navigation["apk_sha256"] or navigation["apk_sha256"] != images["navigation_APK_sha256"]:
        raise RuntimeError("The navigation APK or its compiled sources changed")
    binding = json.loads((OUTPUT / "kernel-binding.json").read_text())
    loader = json.loads((OUTPUT / "loader-validation.json").read_text())
    contents = inspect_gui_initramfs(OUTPUT / "initramfs.cpio.gz")
    if digest(OUTPUT / "kernel.zImage") != binding["sha256"] or digest(KERNEL / "arch/arm/boot/zImage") != binding["sha256"]:
        raise RuntimeError("The bound hardware kernel is stale")
    if not loader["passed"] or loader["kernel_sha256"] != binding["sha256"]:
        raise RuntimeError("The compiled ARM loader was tested with another kernel")
    for name, key in (("ANDROID.EXE", "loader_sha256"), ("ANDCHECK.EXE", "check_loader_sha256")):
        if digest(OUTPUT / "loader" / name) != loader[key]:
            raise RuntimeError("A tested loader executable changed")
    if "PASS: 102 relocation simulations;" not in (OUTPUT / "native-relocation-test.log").read_text(encoding="utf-8-sig"):
        raise RuntimeError("The native page-relocation checks did not pass")
    if args.hardware_test:
        record_hardware_sf_attempt(images, contents)
        record_hardware_test_attempt(images, contents)
    validations = []
    for mode in ("sf", "gui"):
        filename = f"android-{mode}-validation.json"
        result = json.loads((OUTPUT / filename).read_text())
        if (not result["passed"] and not args.hardware_test) or result["initramfs_contents"] != contents:
            raise RuntimeError("Hardware and tested bootstrap/Android init payloads differ")
        if mode == "sf" and not result.get("SDK_SurfaceFlinger_published"):
            raise RuntimeError("The candidate compositor was not observed publishing its service")
        for name, key in (("kernel.zImage", "validation_kernel_sha256"), ("kernel.config", "validation_config_sha256")):
            if digest(OUTPUT / "validation" / name) != result[key]:
                raise RuntimeError("The ARMv5 validation kernel changed after the boot tests")
        if result["system_sha256"] != images["system"]["sha256"] or result["data_seed_sha256"] != images["data_seed"]["sha256"]:
            raise RuntimeError("The tested SD filesystem images changed")
        if result.get("initial_data_source"):
            initial = PROJECT / result["initial_data_source"]
            if not initial.resolve().is_relative_to((PROJECT / "images").resolve()) or digest(initial) != result["initial_data_sha256"]:
                raise RuntimeError("The archived initial /data used for update validation changed")
        require_hashes(OUTPUT, result["files"])
        validations.append({"file": filename, "sha256": digest(OUTPUT / filename)})
    if not args.hardware_test and not all(result[key] for key in ("Launcher_resumed_after_boot_animation", "touch_only_HOME_BACK_MENU_confirmed",
                                      "LatinIME_shown_by_touch_confirmed", "LatinIME_activity_launched_by_touch_confirmed",
                                      "M_real_initial_coordinate_jump_confirmed", "Enter_raw_evdev_bridge_to_Android_both_edges_confirmed",
                                      "Keyguard_unrestricted_input_confirmed",
                                      "memory_pressure_app_switching_without_ANR_confirmed",
                                      "low_memory_policy_64MiB_verified",
                                      "Android_window_and_transition_animations_disabled",
                                      "clean_readonly_system_backing_cache_advice_verified",
                                      "native_Enter_hold_clean_shutdown_verified")):
        raise RuntimeError("The actual desktop and touch-only controls were not verified")
    if contents["sbin/android-init"] != images["init"]["sha256"]:
        raise RuntimeError("The embedded init differs from Android 1.6 SDK init")
    browser = json.loads((OUTPUT / "browser-preferences-validation.json").read_text())
    if not browser["passed"] or (not args.hardware_test and not result.get("Browser_first_run_without_GoogleLoginService_verified")):
        raise RuntimeError("Browser first-run compatibility and preference preservation were not verified")
    for source, key in ((PROJECT / "stage2/gui_browser.h", "header_sha256"),
                        (PROJECT / "stage2/test_browser_preferences.c", "test_source_sha256"),
                        (OUTPUT / "browser-preferences-selftest.log", "test_log_sha256")):
        if digest(source) != browser[key]:
            raise RuntimeError("Browser preference regression evidence is stale")
    for name, actual in (("kernel.config", KERNEL / ".config"), ("System.map", KERNEL / "System.map")):
        if digest(OUTPUT / name) != digest(actual):
            raise RuntimeError("The hardware build artifacts changed")
    config = (OUTPUT / "kernel.config").read_text()
    for feature in ("MACH_SYMBOL_MK500", "CPU_XSCALE", "ARM_THUMB", "AEABI", "FB_MK500", "TOUCHSCREEN_MK500",
                    "MMC_PXA", "INPUT_EVDEV", "INPUT_UINPUT", "INPUT_MK500_ENTER", "BLK_DEV_LOOP", "EXT2_FS", "VFAT_FS",
                    "ANDROID_BINDER_IPC", "ASHMEM", "CGROUP_SCHED", "RTC_INTF_ALARM",
                    "POWER_SUPPLY", "MK500_MAINS", "INOTIFY", "INOTIFY_USER", "ANDROID_LOW_MEMORY_KILLER"):
        if f"CONFIG_{feature}=y\n" not in config:
            raise RuntimeError(f"A5 feature is missing: {feature}")
    for feature in ("MTD", "DEVMEM", "DEVKMEM", "MODULES", "KEXEC", "SUSPEND", "USB_SUPPORT", "SOUND"):
        if f"# CONFIG_{feature} is not set\n" not in config:
            raise RuntimeError(f"Unexpected A5 hardware feature: {feature}")
    end = int(re.search(r"^([0-9a-fA-F]+) B _end$", (OUTPUT / "System.map").read_text(), re.M)[1], 16)
    if end >= 0xc1000000:
        raise RuntimeError("The decompressed kernel overlaps CE5 loader control memory")
    drivers = []
    with zipfile.ZipFile(PROJECT / "images/linux-hardware-boot-a3-427239e8/source-snapshot.zip") as archive:
        for source in sorted((PROJECT / "kernel-overlay").rglob("*")):
            if not source.is_file():
                continue
            relative = source.relative_to(PROJECT / "kernel-overlay")
            if source.read_bytes() != archive.read("android16/kernel-overlay/" + relative.as_posix()):
                raise RuntimeError(f"The A3 hardware baseline changed: {relative}")
            actual = KERNEL / relative
            derived = {"drivers/video/mk500fb.c": ("mk500fb-gui.c", "Framebuffer mode metadata only"),
                       "arch/arm/mach-pxa/symbol-mk500.c": ("symbol-mk500-gui.c", "Register the physical Enter platform device")}
            expected = OUTPUT / derived[relative.as_posix()][0] if relative.as_posix() in derived else source
            if digest(actual) != digest(expected):
                raise RuntimeError(f"The hardware tree contains a different driver: {relative}")
            drivers.append({"file": str(expected.relative_to(PROJECT.parent)), "sha256": digest(expected),
                            "A3_baseline_sha256": digest(source), "change": derived[relative.as_posix()][1] if expected != source else "unchanged"})
    mains = PROJECT / "stage2/mk500-mains.c"
    if digest(mains) != digest(KERNEL / "drivers/power/mk500-mains.c"):
        raise RuntimeError("The hardware tree contains a different external-power driver")
    drivers.append({"file": str(mains.relative_to(PROJECT.parent)), "sha256": digest(mains),
                    "change": "Publish external AC power for the stationary MK500; no battery or MMIO access"})
    for name in ("mk500-enter.c", "mk500-enter.h"):
        source = PROJECT / "stage2" / name
        if digest(source) != digest(KERNEL / "drivers/input/misc" / name):
            raise RuntimeError("The hardware tree contains a stale physical Enter driver")
        drivers.append({"file": str(source.relative_to(PROJECT.parent)), "sha256": digest(source),
                        "change": "GPIO99/DKIN7 physical Enter, hardware-confirmed CE6 register sequence; polling with both-edge debounce"})
    enter = json.loads((OUTPUT / "enter-validation.json").read_text())
    if not enter["passed"] or enter["cases_per_CPU"] != 7:
        raise RuntimeError("The native and ARMv5 physical Enter logic checks did not pass")
    for source, key in ((PROJECT / "stage2/mk500-enter.h", "header_sha256"),
                        (PROJECT / "stage2/mk500-enter.c", "driver_sha256"),
                        (PROJECT / "stage2/test_enter.c", "test_source_sha256"),
                        (OUTPUT / "enter-selftest.log", "test_log_sha256")):
        if digest(source) != enter[key]:
            raise RuntimeError("The physical Enter self-test evidence is stale")
    sources = []
    for folder in ("stage1", "stage2", "shared", "loader", "product", "tools", "bringup", "docs"):
        for source in sorted((PROJECT / folder).rglob("*")):
            if source.is_file() and "__pycache__" not in source.parts:
                sources.append({"file": str(source.relative_to(PROJECT.parent)), "sha256": digest(source)})
    for name in ("image.c", "image.h"):
        source = PROJECT.parent / "loader" / name
        if digest(source) != digest(STAGE / name):
            raise RuntimeError("The compiled bootstrap storage-verification source is stale")
        sources.append({"file": str(source.relative_to(PROJECT.parent)), "sha256": digest(source)})
    for name in ("bootstrap.generated.c", "mk500fb-gui.c", "symbol-mk500-gui.c", "navigation-build.json"):
        source = OUTPUT / name
        sources.append({"file": str(source.relative_to(PROJECT.parent)), "sha256": digest(source)})
    sources.append({"file": "android16/README.md", "sha256": digest(PROJECT / "README.md")})
    for name in ("gui_logic.h", "gui_input.h", "gui_storage.h", "gui_browser.h", "mk500-enter.h"):
        if digest(PROJECT / "stage2" / name) != digest(STAGE / name):
            raise RuntimeError("Bootstrap source copy is stale")
    if digest(OUTPUT / "bootstrap.generated.c") != digest(STAGE / "bootstrap.c"):
        raise RuntimeError("The compiled bootstrap derivation is stale")
    for source, record in ((WORK / "stage2/images/system.ext2", images["system"]),
                            (WORK / "stage2/images/data-seed.ext2", images["data_seed"])):
        if source.stat().st_size != record["bytes"] or digest(source) != record["sha256"]:
            raise RuntimeError("A filesystem seed differs from its manifest")
    shutil.copyfile(PROJECT / "build/source-lock.json", OUTPUT / "source-lock.json")
    report = {"passed": True, "build_integrity_checks_passed": True, "revision": GUI_REVISION,
              "release_type": "hardware_test" if args.hardware_test else "validated",
              "full_GUI_validation_passed": not args.hardware_test,
              "created_utc": datetime.now(timezone.utc).isoformat(),
              "kernel_commit": COMMIT, "kernel_sha256": binding["sha256"], "kernel_end_VA": f"{end:08X}",
              "kernel_config_sha256": digest(OUTPUT / "kernel.config"), "system_map_sha256": digest(OUTPUT / "System.map"),
              "initramfs_contents": contents, "validations": validations, "sources": sources,
              "hardware_driver_sources": drivers, "loader_validation_sha256": digest(OUTPUT / "loader-validation.json"),
              "native_test_log_sha256": digest(OUTPUT / "native-relocation-test.log"), "native_relocation_cases": 102,
              "enter_validation_sha256": digest(OUTPUT / "enter-validation.json"), "enter_native_and_ARMv5_cases": 7,
              "enter_test_log_sha256": digest(OUTPUT / "enter-selftest.log"),
              "android_desktop_verified_in_ARMv5_QEMU": not args.hardware_test, "touch_only_navigation_verified_in_ARMv5_QEMU": not args.hardware_test,
              "LatinIME_verified_in_ARMv5_QEMU": not args.hardware_test, "text_input_activity_opened_by_touch_in_ARMv5_QEMU": not args.hardware_test,
              "M_real_initial_coordinate_jump_verified_in_ARMv5_QEMU": not args.hardware_test,
              "Enter_raw_evdev_to_Android_both_edges_verified_in_ARMv5_QEMU": not args.hardware_test,
              "preserved_A5_data_update_verified_in_ARMv5_QEMU": result["preserved_A5_data_update_verified"],
              "A5_real_MK500_Launcher_confirmed": True,
              "A5_2_real_MK500_M_and_Enter_confirmed_by_user": True,
              "A5_3_real_MK500_performance_and_Enter_hold_test_pending": True,
              "memory_pressure_app_switching_without_ANR_verified_in_ARMv5_QEMU": not args.hardware_test,
              "native_Enter_hold_clean_shutdown_verified_in_ARMv5_QEMU": not args.hardware_test,
              "Browser_first_run_without_GoogleLoginService_verified_in_ARMv5_QEMU": bool(result.get("Browser_first_run_without_GoogleLoginService_verified")),
              "GUI_verification_failure": result.get("failure") if args.hardware_test else None,
              "browser_preferences_validation_sha256": digest(OUTPUT / "browser-preferences-validation.json"),
              "browser_preferences_test_log_sha256": digest(OUTPUT / "browser-preferences-selftest.log"),
              "performance_changes": ["No global SD sync on ordinary input events", "Input traces in RAM",
                                      "Logs collected on request and clean shutdown", "FAT mounted without access-time writes",
                                      "Earlier lowmemorykiller reclaim of background apps", "Window animations disabled",
                                      "One-time advice discards clean backing-file cache only", "Read-only SD timing probe",
                                      "Skip unavailable Google Browser first-run login while preserving other preferences"],
              "Keyguard_unrestricted_input_verified_in_ARMv5_QEMU": not args.hardware_test,
              "Flash_registered": False, "whole_SD_images_copied_to_RAM": False}
    (OUTPUT / "gui-stage-build.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({key: value for key, value in report.items() if key not in ("sources", "hardware_driver_sources", "initramfs_contents")}), flush=True)


if __name__ == "__main__":
    main()
