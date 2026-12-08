#!/usr/bin/env python3
"""Boot SDK init twice in 64 MiB ARMv5 QEMU with loop images on a virtual FAT SD."""
from datetime import datetime, timezone
import json
import re
import stat
import subprocess
import time
from pathlib import Path
from init_stage_common import PROJECT, OUTPUT, digest, inspect_initramfs

WORK = Path("/home/unix/mk500-android16/stage1")
TEST = WORK / "tests"
RESULTS = OUTPUT / "validation"
PASS = "MK500_ANDROID_INIT_TEST_PASS"
FAIL = "MK500_ANDROID_INIT_TEST_FAIL:"
RUNTIME = ("android-stage0.log", "android-init.log", "android-properties.log", "android-kernel.log", "android-mounts.log")


def run(args, log=None):
    result = subprocess.run([str(x) for x in args], stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)
    if log:
        log.write_text(result.stdout)
    if result.returncode:
        raise RuntimeError(f"Command failed ({result.returncode}): {args[0]}\n{result.stdout[-5000:]}")
    return result.stdout


def checked_regular_file(path):
    if not path.resolve().is_relative_to(TEST.resolve()) or not stat.S_ISREG(path.stat().st_mode):
        raise RuntimeError(f"Virtual filesystem target must be an ordinary file under {TEST}: {path}")


def copy_from_sd(sd, name, target):
    if target.exists():
        resolved = target.resolve()
        if not (resolved.is_relative_to(TEST.resolve()) or resolved.is_relative_to(RESULTS.resolve())) or not stat.S_ISREG(target.stat().st_mode):
            raise RuntimeError(f"Unexpected validation output target: {target}")
        # mcopy -o covers DOS destinations, but asks on /dev/tty for Unix overwrites.
        target.unlink()
    run(["mcopy", "-i", sd, f"::/ANDROID16_INIT_RUN/{name}", target])


def boot(sd, number):
    serial, hostlog = RESULTS / f"boot-{number}-serial.log", RESULTS / f"boot-{number}-qemu.log"
    serial.write_text("")
    args = ["qemu-system-arm", "-M", "versatilepb", "-cpu", "arm926", "-m", "64",
            "-display", "none", "-monitor", "none", "-serial", f"file:{serial}", "-nic", "none",
            "-no-reboot", "-kernel", str(RESULTS / "kernel.zImage"),
            "-append", "console=ttyAMA0 mem=62M rw init=/init loglevel=7 panic=0 androidboot.hardware=mk500 mk500.test=headless",
            "-drive", f"if=sd,file={sd},format=raw,cache=writethrough"]
    started = time.monotonic()
    with hostlog.open("w") as output:
        process = subprocess.Popen(args, stdout=output, stderr=subprocess.STDOUT)
        try:
            while True:
                text = serial.read_text(errors="replace")
                if FAIL in text:
                    raise RuntimeError(f"Android init boot {number} failed:\n{text[-5000:]}")
                if PASS in text:
                    break
                if process.poll() is not None:
                    raise RuntimeError(f"QEMU exited before init verification: {hostlog.read_text(errors='replace')[-4000:]}")
                if time.monotonic() - started > 120:
                    raise RuntimeError(f"Android init boot {number} timed out:\n{text[-5000:]}")
                time.sleep(0.2)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
    return round(time.monotonic() - started, 2)


def inspect_boot(sd, number, images):
    folder = RESULTS / f"boot-{number}"
    folder.mkdir(exist_ok=True)
    for name in RUNTIME:
        copy_from_sd(sd, name, folder / name)
    log = (folder / "android-init.log").read_text()
    props = (folder / "android-properties.log").read_text()
    required = ["probe_PPID=1", "PID1_executable=/sbin/android-init", f'PID1_SHA256={images["init"]["sha256"]}',
                "system_mount=ext2 read-only", "data_mount=ext2 read-write", "system_write_open_result=-30",
                "Android_getprop_wait_status=0", "Android_version=1.6", "Android_property_service=confirmed",
                "init.svc.mk500_probe=running", f"data_boot_counter_before={number - 1}\n",
                f"data_boot_counter_after={number}\n", "CHECK_OK:"]
    for item in required:
        if item not in log:
            raise RuntimeError(f"Boot {number} did not confirm {item}")
    if "[ro.build.version.sdk]: [4]" not in props:
        raise RuntimeError("The SDK userspace is not Android API 4")
    system = TEST / f"system-after-{number}.ext2"
    data = TEST / f"data-after-{number}.ext2"
    for name, target in (("system.ext2", system), ("data.ext2", data)):
        copy_from_sd(sd, name, target)
        checked_regular_file(target)
        run(["e2fsck", "-fn", target], folder / (name + "-fsck.log"))
    if digest(system) != images["system"]["sha256"]:
        raise RuntimeError("Android changed the read-only system image")
    counter = run(["debugfs", "-R", "cat /mk500/boot-counter.txt", data])
    if counter.splitlines()[-1].strip() != str(number):
        raise RuntimeError("Persistent boot counter differs from the probe")
    return {"boot": number, "verified": True, "data_boot_counter": number,
            "system_image_unchanged": True, "ext2_checks_passed_after_unmount": True,
            "free_RAM_KiB": int(re.search(r"free_RAM_KiB=(\d+)", log)[1]),
            "logs": [{"file": str((folder / name).relative_to(OUTPUT)), "sha256": digest(folder / name)} for name in RUNTIME]}


def main():
    TEST.mkdir(parents=True, exist_ok=True)
    RESULTS.mkdir(parents=True, exist_ok=True)
    images = json.loads((OUTPUT / "android-images.json").read_text())
    contents = inspect_initramfs(RESULTS / "initramfs.cpio.gz")
    for source, expected in ((WORK / "images/system.ext2", images["system"]),
                             (WORK / "images/data-seed.ext2", images["data_seed"])):
        if source.stat().st_size != expected["bytes"] or digest(source) != expected["sha256"]:
            raise RuntimeError(f"Prepared filesystem image changed: {source}")
    sd = TEST / "sd-init-a4.img"
    if sd.exists():
        checked_regular_file(sd)
    with sd.open("wb") as disk:
        disk.truncate(256 * 1024 * 1024)
    checked_regular_file(sd)
    run(["mkfs.fat", "-F", "16", "-n", "MK500TEST", "--invariant", sd], RESULTS / "virtual-sd-mkfs.log")
    run(["mmd", "-i", sd, "::/ANDROID16_INIT_RUN"])
    calibration = PROJECT / "images/linux-hardware-boot-a3-427239e8/touch-calibration.txt"
    for source, name in ((WORK / "images/system.ext2", "system.ext2"),
                         (WORK / "images/data-seed.ext2", "data.ext2"), (calibration, "touch-calibration.txt")):
        run(["mcopy", "-o", "-i", sd, source, f"::/ANDROID16_INIT_RUN/{name}"])
    boots = []
    for number in (1, 2):
        elapsed = boot(sd, number)
        result = inspect_boot(sd, number, images)
        result["elapsed_seconds"] = elapsed
        boots.append(result)
        print(json.dumps({k: v for k, v in result.items() if k != "logs"}), flush=True)
    report = {"passed": True, "revision": "A4", "created_utc": datetime.now(timezone.utc).isoformat(),
              "execution": "QEMU VersatilePB / ARM926 / 64 MiB; userspace validation, not MK500 board emulation",
              "real_MK500_validated": False, "physical_SD_or_Flash_modified": False,
              "android_init_PID1_confirmed": True, "SDK_dynamic_getprop_from_SD_confirmed": True,
              "loop_ext2_RO_RW_confirmed": True, "data_persistence_between_boots_confirmed": True,
              "system_image_unchanged": True, "filesystem_checks_passed": True,
              "initramfs_contents": contents, "validation_kernel_sha256": digest(RESULTS / "kernel.zImage"),
              "validation_config_sha256": digest(RESULTS / "kernel.config"),
              "system_sha256": images["system"]["sha256"], "data_seed_sha256": images["data_seed"]["sha256"],
              "boots": boots}
    (OUTPUT / "android-init-validation.json").write_text(json.dumps(report, indent=2) + "\n")
    print("PASS: SDK Android init is PID1; getprop runs from SD; /data persists across two ARMv5 boots", flush=True)


if __name__ == "__main__":
    main()
