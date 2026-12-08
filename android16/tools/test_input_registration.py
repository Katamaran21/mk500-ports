#!/usr/bin/env python3
"""Replay the driver capabilities through the actual Linux 2.6.29 type gate.

The legacy parameter helper and input_event gate are taken verbatim from
the pinned kernel. MMIO, locking and downstream handlers are not emulated.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import zipfile

ROOT = Path(__file__).resolve().parents[1]
DRIVER = "kernel-overlay/drivers/input/touchscreen/mk500ts.c"
EXPECTED = "ARMv5 legacy input registration self-test passed (2 cases)\n"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def function(source, name):
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    match = re.search(r"^[\w \t*]+\b" + re.escape(name) + r"\s*\([^;]*?\)\s*\{", source, re.M)
    if not match:
        raise RuntimeError(f"Kernel function not found: {name}")
    start = source.index("{", match.start())
    depth = 1
    end = start + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


def setup(source, name):
    begin = source.index("    p->input->name = ")
    end = source.index("    rc = input_register_device(p->input);", begin)
    return "static void " + name + "(struct mk500ts *p, struct platform_device *pdev) {\n" + source[begin:end] + "}\n"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--kernel-dir", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    args = parser.parse_args()
    kernel_driver = args.kernel_dir / DRIVER.removeprefix("kernel-overlay/")
    if digest(kernel_driver) != digest(ROOT / DRIVER):
        raise RuntimeError("Kernel tree has not received the current touch driver")
    header = args.kernel_dir / "include/linux/input.h"
    core = args.kernel_dir / "drivers/input/input.c"
    header_text, core_text = header.read_text(), core.read_text()
    with zipfile.ZipFile(ROOT / "images/linux-hardware-boot-a2-dac0d918/source-snapshot.zip") as archive:
        previous = archive.read("android16/" + DRIVER)
    current_driver = (ROOT / DRIVER).read_text()
    access_functions = ("elapsed", "wait_status", "reserve_codec", "codec_read", "codec_write", "codec_update", "convert")
    for name in access_functions:
        if function(previous.decode(), name) != function(current_driver, name):
            raise RuntimeError(f"The registration fix unexpectedly changes hardware access: {name}")
    before_alloc = "    p->input = input_allocate_device();"
    if function(previous.decode(), "mk500ts_probe").split(before_alloc)[0] != function(current_driver, "mk500ts_probe").split(before_alloc)[0]:
        raise RuntimeError("The registration fix unexpectedly changes hardware initialization")
    source = r'''#include <linux/input.h>
typedef _Bool bool;
#define BIT_WORD(n) ((n) / 32)
#define BIT_MASK(n) (1UL << ((n) % 32))
struct device { int unused; };
struct platform_device { struct device dev; };
struct input_dev {
    const char *name, *phys;
    struct input_id id;
    struct { struct device *parent; } dev;
    unsigned long evbit[1], absbit[2], keybit[(KEY_CNT+31)/32];
    int absmin[ABS_CNT], absmax[ABS_CNT], absfuzz[ABS_CNT], absflat[ABS_CNT], abs[ABS_CNT];
    int event_lock, down;
};
struct mk500ts { struct input_dev *input; };
static void __set_bit(unsigned int bit, unsigned long *map) { map[BIT_WORD(bit)] |= BIT_MASK(bit); }
static int test_bit(unsigned int bit, const unsigned long *map) { return !!(map[BIT_WORD(bit)] & BIT_MASK(bit)); }
#define spin_lock_irqsave(lock, flags) do { (void)(lock); (flags)=0; } while(0)
#define spin_unlock_irqrestore(lock, flags) do { (void)(lock); (void)(flags); } while(0)
#define add_input_randomness(type, code, value) do { (void)(type); (void)(code); (void)(value); } while(0)
/* Only the downstream sink is stubbed; support checks come from input.c. */
static void input_handle_event(struct input_dev *dev, unsigned int type, unsigned int code, int value) {
    if(type==EV_ABS && code<ABS_CNT && test_bit(code,dev->absbit)) dev->abs[code]=value;
    if(type==EV_KEY && code==BTN_TOUCH && test_bit(code,dev->keybit)) dev->down=!!value;
}
'''
    source += function(core_text, "is_event_supported") + "\n"
    source += function(core_text, "input_event") + "\n"
    for name in ("input_report_abs", "input_report_key", "input_set_abs_params"):
        source += function(header_text, name) + "\n"
    source += setup(previous.decode(), "setup_a2")
    source += setup(current_driver, "setup_current")
    source += r'''
static struct input_dev prior, current;
static struct platform_device device;
static struct mk500ts p;
static long syscall3(long nr,long a,long b,long c) {
    register long r0 asm("r0")=a,r1 asm("r1")=b,r2 asm("r2")=c,r7 asm("r7")=nr;
    asm volatile("swi 0" : "+r"(r0) : "r"(r1),"r"(r2),"r"(r7) : "memory","cc"); return r0;
}
static void output(const char *s) { int n=0; while(s[n]) n++; syscall3(4,1,(long)s,n); }
static void send_contact(struct input_dev *dev) {
    input_report_abs(dev,ABS_X,2800); input_report_abs(dev,ABS_Y,1800);
    input_report_abs(dev,ABS_PRESSURE,1); input_report_key(dev,BTN_TOUCH,1);
}
__attribute__((noreturn)) void _start(void) {
    int bad;
    p.input=&prior; setup_a2(&p,&device); send_contact(&prior);
    bad=test_bit(EV_ABS,prior.evbit) || !test_bit(ABS_X,prior.absbit) || !test_bit(ABS_Y,prior.absbit) ||
        prior.abs[ABS_X]!=0 || prior.abs[ABS_Y]!=0 || prior.abs[ABS_PRESSURE]!=0 || !prior.down;
    p.input=&current; setup_current(&p,&device); send_contact(&current);
    bad=bad || !test_bit(EV_ABS,current.evbit) || current.abs[ABS_X]!=2800 ||
        current.abs[ABS_Y]!=1800 || current.abs[ABS_PRESSURE]!=1 || !current.down;
    input_report_key(&current,BTN_TOUCH,0); bad=bad || current.down;
    output(bad ? "FAIL legacy input registration regression\n" :
        "ARMv5 legacy input registration self-test passed (2 cases)\n");
    syscall3(1,bad,0,0); for(;;) {}
}
'''
    generated = args.build_dir / "input-registration-test.c"
    generated.write_text(source)
    binary = args.build_dir / "input-registration-test"
    compiler = "/home/unix/mk500-android16/toolchains/arm-eabi-4.4.0/bin/arm-eabi-gcc"
    subprocess.run([compiler, "-mcpu=xscale", "-marm", "-mfloat-abi=soft", "-Os", "-fno-builtin",
                    "-ffreestanding", "-static", "-nostdlib", "-Wall", "-Wextra",
                    "-I" + str(args.build_dir / "include"), "-I/home/unix/mk500-android16/headers/include",
                    str(generated), "-Wl,-e,_start", "-Wl,--build-id=none", "-o", str(binary)], check=True)
    result = subprocess.run(["qemu-arm", "-cpu", "arm926", str(binary)], capture_output=True, text=True, timeout=20)
    (ROOT / "build/input-registration-selftest.log").write_text(result.stdout + result.stderr)
    if result.returncode or result.stdout != EXPECTED or result.stderr:
        raise RuntimeError("Legacy input registration regression did not pass: " + result.stdout + result.stderr)
    shutil.copyfile(binary, ROOT / "build/input-registration-test")
    shutil.copyfile(generated, ROOT / "build/input-registration-test.c")
    report = {
        "passed": True, "revision": "A3", "cases": 2,
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "scope": "actual driver capability setup, legacy input_set_abs_params and input_event type gate",
        "execution": "qemu-arm -cpu arm926", "MMIO_and_evdev_emulated": False,
        "baseline_A2_zero_coordinates_reproduced": True, "current_X_Y_and_pen_delivered": True,
        "kernel_sha256": digest(ROOT / "build/kernel.zImage"),
        "touch_driver_sha256": digest(ROOT / DRIVER),
        "kernel_input_header_sha256": digest(header), "kernel_input_core_sha256": digest(core),
        "previous_A2_touch_driver_sha256": hashlib.sha256(previous).hexdigest(),
        "hardware_access_unchanged_from_A2": True, "hardware_access_functions": list(access_functions),
        "test_binary_sha256": digest(ROOT / "build/input-registration-test"),
        "test_log_sha256": digest(ROOT / "build/input-registration-selftest.log"),
        "test_source_sha256": digest(generated),
        "hardware_touch_calibration_validated": False,
    }
    (ROOT / "build/input-registration-validation.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
