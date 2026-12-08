#!/usr/bin/env python3
"""Exercise the SDK compositor/framework on ARMv5 with 64 MiB and file-backed SD.

The VersatilePB framebuffer is a software fixture, not MK500 hardware emulation.
Only ordinary files under the WSL stage2 test directory are formatted or written.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import shutil
import stat
import subprocess
import time

from init_stage_common import cpio_files, digest
from gui_stage_common import framebuffer_png, GUI_REVISION

PROJECT = Path(__file__).resolve().parents[1]
OUTPUT = PROJECT / "build/gui-a5"
STAGE = Path("/home/unix/mk500-android16/stage2")
TEST = STAGE / "tests"
RESULTS = OUTPUT / "validation"
KIT = "ANDROID16_GUI_RUN"
RUNTIME = ("android-stage0.log", "android-gui.log", "android-return.log",
           "android-services.log", "android-properties.log", "android-logcat.log",
           "android-activity.log", "android-kernel.log", "android-mounts.log",
           "android-screen.rgb565", "android-keyboard.rgb565", "return-status.txt",
           "android-input.log", "android-meminfo.log", "android-ps.log",
           "android-input-method.log", "android-controls-start.log", "android-keyboard-activity-start.log",
           "android-command-timeout.log", "android-storage.log", "android-memory-stress.log",
           "android-binder.log", "android-java-system.log", "android-java-browser.log")


def run(args, log=None):
    result = subprocess.run([str(a) for a in args], stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, timeout=60)
    if log:
        log.write_text(result.stdout)
    if result.returncode:
        raise RuntimeError(f"{args[0]} failed ({result.returncode}):\n{result.stdout[-5000:]}")
    return result.stdout


def checked_file(path):
    if not path.resolve().is_relative_to(TEST.resolve()) or not stat.S_ISREG(path.stat().st_mode):
        raise RuntimeError(f"Virtual SD target must be an ordinary file under {TEST}: {path}")


def inspect_ramdisk():
    files = cpio_files(RESULTS / "initramfs.cpio.gz")
    expected = {"init": OUTPUT / "mk500-stage0", "sbin/mk500-stage0": OUTPUT / "mk500-stage0",
                "sbin/android-init": OUTPUT / "android-init", "init.rc": PROJECT / "stage2/init.rc",
                "init.mk500.rc": PROJECT / "stage2/init.mk500.rc", "default.prop": PROJECT / "stage2/default.prop"}
    if set(files) != set(expected):
        raise RuntimeError("Unexpected A5 initramfs files")
    report = {}
    for name, source in expected.items():
        if files[name] != source.read_bytes():
            raise RuntimeError(f"Validation kernel embeds a stale {name}")
        report[name] = hashlib.sha256(files[name]).hexdigest()
    return report


def prepare_sd(mode, images, data_source):
    sd = TEST / f"sd-gui-a5-{mode}.img"
    if sd.exists():
        checked_file(sd)
    with sd.open("wb") as disk:
        disk.truncate(512 * 1024 * 1024)
    checked_file(sd)
    run(["mkfs.fat", "-F", "16", "-n", "MK500GUI", "--invariant", sd], RESULTS / f"{mode}-virtual-sd-mkfs.log")
    run(["mmd", "-i", sd, f"::/{KIT}"])
    data = {"bytes": data_source.stat().st_size, "sha256": digest(data_source)}
    for source, name, item in ((STAGE / "images/system.ext2", "system.ext2", images["system"]),
                               (data_source, "data.ext2", data)):
        if source.stat().st_size != item["bytes"] or digest(source) != item["sha256"]:
            raise RuntimeError(f"Prepared A5 image changed: {source}")
        run(["mcopy", "-i", sd, source, f"::/{KIT}/{name}"])
    calibration = PROJECT / "images/linux-hardware-boot-a3-427239e8/touch-calibration.txt"
    run(["mcopy", "-i", sd, calibration, f"::/{KIT}/touch-calibration.txt"])
    return sd


def boot(sd, mode, limit):
    # Live reads/writes stay on ext4: DrvFS can return ENODATA on a concurrent read.
    serial = TEST / f"{mode}-serial.log"
    hostlog = TEST / f"{mode}-qemu.log"
    serial.write_text("")
    args = ["qemu-system-arm", "-M", "versatilepb", "-cpu", "arm926", "-m", "64",
            # Keep ARM timer deadlines tied to executed guest instructions.
            # With host-time pacing this legacy kernel advanced only 156s
            # during an approximately 11-minute stalled validation attempt.
            # This is a functional check, not a hardware performance measure.
            "-icount", "shift=3,align=off,sleep=off",
            "-display", "none", "-monitor", "none", "-serial", f"file:{serial}", "-nic", "none",
            "-no-reboot", "-kernel", str(RESULTS / "kernel.zImage"),
            "-append", f"console=ttyAMA0 mem=62M rw init=/init loglevel=7 panic=0 androidboot.hardware=mk500 mk500.test={mode}",
            "-drive", f"if=sd,file={sd},format=raw,cache=writethrough"]
    marker = "MK500_ANDROID_SF_TEST_PASS" if mode == "sf" else "MK500_ANDROID_GUI_TEST_PASS"
    started = time.monotonic()
    failure = None
    with hostlog.open("w") as output:
        process = subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT)
        try:
            while True:
                text = serial.read_text(errors="replace")
                if "TEST_FAIL:" in text:
                    failure = f"Android {mode} failed:\n{text[-6000:]}"
                    break
                if "Kernel panic" in text:
                    failure = f"Android {mode} kernel panic:\n{text[-6000:]}"
                    break
                if marker in text:
                    break
                if process.poll() is not None:
                    failure = f"QEMU exited before verification:\n{hostlog.read_text(errors='replace')[-3000:]}\n{text[-4000:]}"
                    break
                if time.monotonic() - started > limit:
                    failure = f"Android {mode} timed out:\n{text[-6000:]}"
                    break
                time.sleep(0.2)
        except Exception as error:
            failure = f"Host validation failed: {error}"
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
    shutil.copyfile(serial, RESULTS / serial.name)
    shutil.copyfile(hostlog, RESULTS / hostlog.name)
    return round(time.monotonic() - started, 2), failure


def collect(sd, mode):
    folder = RESULTS / mode
    folder.mkdir(exist_ok=True)
    for name in RUNTIME:
        destination = folder / name
        missing = folder / f"{name}.missing.txt"
        if missing.exists():
            if not missing.is_file() or not missing.resolve().is_relative_to(RESULTS.resolve()):
                raise RuntimeError("Unexpected missing-file diagnostic path")
            missing.unlink()
        if destination.exists():
            if not destination.is_file() or not destination.resolve().is_relative_to(RESULTS.resolve()):
                raise RuntimeError("Unexpected result path")
            destination.unlink()
        result = subprocess.run(["mcopy", "-i", str(sd), f"::/{KIT}/{name}", str(destination)],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)
        if result.returncode:
            (folder / f"{name}.missing.txt").write_text(result.stdout)
    return folder


def check_images(sd, folder, images):
    for name in ("system", "data"):
        target = TEST / f"{folder.name}-{name}-after.ext2"
        if target.exists():
            checked_file(target)
            target.unlink()
        run(["mcopy", "-i", sd, f"::/{KIT}/{name}.ext2", target])
        checked_file(target)
        run(["e2fsck", "-fn", target], folder / f"{name}-fsck.log")
        if name == "system" and digest(target) != images["system"]["sha256"]:
            raise RuntimeError("The read-only Android system image changed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", choices=("sf", "gui"), default="sf")
    parser.add_argument("--timeout", type=int, default=720)
    parser.add_argument("--data-image", type=Path, help="Use a read-only archived /data source to check a preserved-data update")
    args = parser.parse_args()
    TEST.mkdir(parents=True, exist_ok=True)
    RESULTS.mkdir(parents=True, exist_ok=True)
    ramdisk = inspect_ramdisk()
    images = json.loads((OUTPUT / "android-images.json").read_text())
    data_source = args.data_image if args.data_image else STAGE / "images/data-seed.ext2"
    if data_source.is_symlink() or not data_source.is_file() or data_source.stat().st_size != images["data_seed"]["bytes"]:
        raise RuntimeError("The initial /data source must be an ordinary ext2 file of the expected size")
    if args.data_image and not data_source.resolve().is_relative_to((PROJECT / "images").resolve()):
        raise RuntimeError("Preserved /data validation uses an archived file under android16/images, never a physical SD")
    initial_data_sha256 = digest(data_source)
    run(["e2fsck", "-fn", data_source], RESULTS / f"{args.mode}-initial-data-fsck.log")
    sd = prepare_sd(args.mode, images, data_source)
    elapsed, failure = boot(sd, args.mode, args.timeout)
    folder = collect(sd, args.mode)
    if failure:
        raise RuntimeError(f"{failure}\nSaved logs: {folder}")
    log = (folder / "android-gui.log").read_text()
    if "SurfaceFlinger_service=published" not in log:
        raise RuntimeError("The SDK compositor did not publish its Binder service")
    if args.mode == "gui":
        for marker in ("Android_boot_completed=1\nLauncher_resumed=1\nBoot_animation_stopped=1",
                       "Touch_navigation_HOME_BACK_MENU=confirmed", "LatinIME_shown_by_touch=confirmed",
                       "Text_input_activity_launched_by_touch=confirmed",
                       "M_initial_contact_jump_navigation=confirmed",
                       "Enter_raw_evdev_bridge_Android_DOWN_UP=confirmed",
                       "Browser_first_run_login=",
                       "Memory_pressure_app_switching=confirmed; Launcher resumed",
                       "memory_pressure_validation_result=0",
                       "system_backing_fadvise_result=0",
                       "Periodic_SD_diagnostics=disabled",
                       "touch_only_validation_result=0"):
            if marker not in log:
                raise RuntimeError(f"Android GUI did not confirm {marker}")
        activity = (folder / "android-activity.log").read_text()
        if not any("mResumedActivity:" in line and "com.android.launcher" in line for line in activity.splitlines()):
            raise RuntimeError("Launcher is not the resumed activity in the final capture")
        if "mBooting=false mBooted=true" not in activity:
            raise RuntimeError("ActivityManager still considers Android to be booting")
        keyboard = (folder / "android-keyboard.rgb565").read_bytes()
        if len(keyboard) != 320 * 240 * 2:
            raise RuntimeError("The LatinIME framebuffer capture is incomplete")
        app_log = (folder / "android-logcat.log").read_text()
        if "Keyguard_restricted_after=false" not in app_log:
            raise RuntimeError("The controls service did not confirm unrestricted Android input")
        if "Enter DOWN" not in app_log or "Enter UP" not in app_log:
            raise RuntimeError("The application did not receive both Enter edges")
        if "Animations_disabled=true" not in app_log:
            raise RuntimeError("Android window/transition animations were not disabled")
        if "ANR in process:" in app_log:
            raise RuntimeError("An application stopped responding during the memory-pressure scenario")
        input_log = (folder / "android-input.log").read_text()
        if "Physical_Enter_hold=SAFE_CE5_RETURN after 5000ms" not in input_log:
            raise RuntimeError("Native Enter hold did not request the clean shutdown")
        storage_log = (folder / "android-storage.log").read_text()
        if "768,1280,1792,4096,5120,6144" not in storage_log:
            raise RuntimeError("The running low-memory policy differs from the requested 64 MiB settings")
    screen = (folder / "android-screen.rgb565").read_bytes()
    if len(screen) != 320 * 240 * 2 or len(set(screen[i:i+2] for i in range(0, len(screen), 2))) < 4:
        raise RuntimeError("The Android framebuffer capture is missing or blank")
    ppm = bytearray()
    for index in range(0, len(screen), 2):
        color = screen[index] | (screen[index+1] << 8)
        ppm.extend((((color >> 11) & 31) * 255 // 31,
                    ((color >> 5) & 63) * 255 // 63, (color & 31) * 255 // 31))
    (folder / "android-screen.ppm").write_bytes(b"P6\n320 240\n255\n" + ppm)
    framebuffer_png(screen, folder / "android-screen.png")
    if args.mode == "gui":
        framebuffer_png(keyboard, folder / "android-keyboard.png")
    check_images(sd, folder, images)
    browser_login_confirmed = False
    if args.mode == "gui":
        preferences = run(["debugfs", "-R", "cat /data/com.android.browser/shared_prefs/com.android.browser_preferences.xml",
                           TEST / "gui-data-after.ext2"], folder / "browser-preferences-after.log")
        if '<boolean name="login_initialized" value="true"' not in preferences:
            raise RuntimeError("Browser first-run credentials initialization was not persisted")
        browser_login_confirmed = True
    if digest(data_source) != initial_data_sha256:
        raise RuntimeError("The archived initial /data source changed during validation")
    report = {"passed": True, "revision": GUI_REVISION, "mode": args.mode,
              "created_utc": datetime.now(timezone.utc).isoformat(), "elapsed_seconds": elapsed,
              "execution": "QEMU VersatilePB / ARM926 ARMv5 / 64 MiB / single-buffer software framebuffer",
              "emulator_clock": "instruction count: shift=3, align=off, sleep=off; no hardware performance claim",
              "MK500_hardware_validated": False, "physical_SD_or_Flash_modified": False,
              "SDK_SurfaceFlinger_published": True, "Android_framebuffer_rendered": True,
              "Android_framework_and_Launcher_booted": args.mode == "gui",
              "Launcher_resumed_after_boot_animation": args.mode == "gui",
              "touch_only_HOME_BACK_MENU_confirmed": args.mode == "gui",
              "LatinIME_shown_by_touch_confirmed": args.mode == "gui",
              "LatinIME_activity_launched_by_touch_confirmed": args.mode == "gui",
              "M_real_initial_coordinate_jump_confirmed": args.mode == "gui",
              "Enter_raw_evdev_bridge_to_Android_both_edges_confirmed": args.mode == "gui",
              "Keyguard_unrestricted_input_confirmed": args.mode == "gui",
              "memory_pressure_app_switching_without_ANR_confirmed": args.mode == "gui",
              "low_memory_policy_64MiB_verified": args.mode == "gui",
              "Android_window_and_transition_animations_disabled": args.mode == "gui",
              "clean_readonly_system_backing_cache_advice_verified": args.mode == "gui",
              "native_Enter_hold_clean_shutdown_verified": args.mode == "gui",
              "Browser_first_run_without_GoogleLoginService_verified": browser_login_confirmed,
              "periodic_runtime_SD_diagnostics_disabled": args.mode == "gui",
              "physical_Enter_GPIO_MMIO_emulated": False,
              "system_image_unchanged": True, "ext2_checks_after_clean_unmount_passed": True,
              "validation_kernel_sha256": digest(RESULTS / "kernel.zImage"),
              "validation_config_sha256": digest(RESULTS / "kernel.config"),
              "system_sha256": images["system"]["sha256"], "data_seed_sha256": images["data_seed"]["sha256"],
              "initial_data_sha256": initial_data_sha256,
              "initial_data_source": str(data_source.relative_to(PROJECT)) if args.data_image else None,
              "preserved_A5_data_update_verified": bool(args.data_image),
              "initramfs_contents": ramdisk,
              "files": [{"file": str(p.relative_to(OUTPUT)), "sha256": digest(p)}
                        for p in sorted(folder.iterdir()) if p.is_file()]}
    (OUTPUT / f"android-{args.mode}-validation.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({k: v for k, v in report.items() if k not in ("files", "initramfs_contents")}), flush=True)


if __name__ == "__main__":
    main()
