#!/usr/bin/env python3
"""Execute the shared physical Enter logic on native and ARMv5 CPUs."""
from datetime import datetime, timezone
import json
from pathlib import Path
import shutil
import subprocess
from gui_stage_common import PROJECT, OUTPUT, digest

WORK = Path("/home/unix/mk500-android16")
TEST = WORK / "stage2/tests/enter"


def main():
    TEST.mkdir(parents=True, exist_ok=True)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    original = PROJECT / "stage2/test_enter.c"
    source = TEST / "test_enter.c"
    # The 32-bit 2009 compiler cannot stat modern DrvFS inode numbers.
    shutil.copyfile(original, source)
    shutil.copyfile(PROJECT / "stage2/mk500-enter.h", TEST / "mk500-enter.h")
    include = TEST
    native, arm = TEST / "enter-native", TEST / "enter-armv5"
    subprocess.run(["gcc", "-DTEST_NATIVE", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{include}", str(source), "-o", str(native)], check=True)
    compiler = WORK / "toolchains/arm-eabi-4.4.0/bin/arm-eabi-gcc"
    subprocess.run([str(compiler), "-mcpu=xscale", "-marm", "-mfloat-abi=soft", "-Os",
                    "-fno-builtin", "-ffreestanding", "-static", "-nostdlib", "-Wall", "-Wextra", "-Werror",
                    f"-I{include}", str(source), "-Wl,-e,_start", "-Wl,--build-id=none", "-o", str(arm)], check=True)
    outputs = []
    for command, expected in (([native], "Native Enter self-test passed (7 cases)\n"),
                              (["qemu-arm", "-cpu", "arm926", arm], "ARMv5 Enter self-test passed (7 cases)\n")):
        result = subprocess.run([str(x) for x in command], capture_output=True, text=True, timeout=20)
        outputs.append(result.stdout + result.stderr)
        if result.returncode or result.stderr or result.stdout != expected:
            raise RuntimeError("Enter self-test failed: " + result.stdout + result.stderr)
    log = OUTPUT / "enter-selftest.log"
    log.write_text("".join(outputs))
    report = {"passed": True, "revision": "A5.1", "cases_per_CPU": 7,
              "created_utc": datetime.now(timezone.utc).isoformat(),
              "execution": ["native GCC", "qemu-arm -cpu arm926 / ARMv5"],
              "both_edges_debounced": True, "held_Enter_has_no_repeat": True,
              "time_wrap_checked": True, "other_DKIN_bits_ignored": True,
              "GPIO99_only_and_CKEN19_register_preservation_checked": True,
              "factory_register_sequence_checked": True, "hardware_MMIO_executed": False,
              "header_sha256": digest(PROJECT / "stage2/mk500-enter.h"),
              "driver_sha256": digest(PROJECT / "stage2/mk500-enter.c"),
              "test_source_sha256": digest(original), "test_log_sha256": digest(log),
              "native_binary_sha256": digest(native), "ARMv5_binary_sha256": digest(arm)}
    (OUTPUT / "enter-validation.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report), flush=True)


if __name__ == "__main__":
    main()
