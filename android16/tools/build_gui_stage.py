#!/usr/bin/env python3
"""Build isolated A5 GUI kernels/images; A3/A4 and physical media stay intact."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import build_init_stage as shared
from gui_stage_common import GUI_REVISION

PROJECT = Path(__file__).resolve().parents[1]
WORK = Path("/home/unix/mk500-android16")
STAGE = WORK / "stage2"
BUILD = STAGE / "build"
OUTPUT = PROJECT / "build/gui-a5"
TOOLCHAIN = WORK / "toolchains/arm-eabi-4.4.0/bin/arm-eabi-"
COMMIT = shared.COMMIT


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def run(args, log):
    shared.run(args, log)


def prepare_images():
    images = STAGE / "images"
    images.mkdir(parents=True, exist_ok=True)
    baseline = json.loads((PROJECT / "build/init-a4/android-images.json").read_text())
    system = images / "system.ext2"
    if not system.exists():
        if digest(WORK / "stage1/images/system.ext2") != baseline["system"]["sha256"]:
            raise RuntimeError("The A4 system baseline changed")
        shutil.copyfile(WORK / "stage1/images/system.ext2", system)
        props = (WORK / "stage1/system-root/build.prop").read_text()
        changes = {"ro.product.model": "Symbol MK500", "ro.product.device": "mk500", "ro.product.board": "pxa270",
                   "ro.product.brand": "Symbol", "ro.sf.lcd_density": "120", "dalvik.vm.heapsize": "16m",
                   "ro.kernel.android.checkjni": "0", "ro.config.nocheckin": "yes"}
        current = {}
        for line in props.splitlines():
            if "=" in line and not line.startswith("#"):
                current[line.split("=", 1)[0]] = line
        for key, value in changes.items():
            current[key] = f"{key}={value}"
        (BUILD / "build.prop").write_text("\n".join(current.values()) + "\n")
        commands = ["rm /build.prop", f"write {BUILD / 'build.prop'} /build.prop",
                    "set_inode_field /build.prop mode 0100644", "set_inode_field /build.prop uid 0", "set_inode_field /build.prop gid 0",
                    "rm /app/Phone.apk", "rm /app/Mms.apk", "rm /app/OpenWnn.apk", "rm /app/PinyinIME.apk"]
        (BUILD / "system-patch.debugfs").write_text("\n".join(commands) + "\n")
        run(["debugfs", "-w", "-f", BUILD / "system-patch.debugfs", system], OUTPUT / "system-patch.log")
    data = images / "data-seed.ext2"
    if not data.exists():
        with data.open("xb") as target:
            target.truncate(128 * 1024 * 1024)
        if not data.resolve().is_relative_to(images.resolve()) or not stat.S_ISREG(data.stat().st_mode):
            raise RuntimeError("Ext2 creation target must be a regular image file under the stage directory")
        run(["mke2fs", "-q", "-t", "ext2", "-b", "4096", "-I", "128", "-O", "none,filetype,sparse_super,large_file",
             "-m", "0", "-L", "MK500_GUI_DATA", "-d", WORK / "stage1/data-root", data], OUTPUT / "data-mkfs.log")
    for image in (system, data):
        run(["e2fsck", "-fn", image], OUTPUT / (image.name + "-fsck.log"))
    navigation = OUTPUT / "MK500Controls.apk"
    if not navigation.is_file():
        raise RuntimeError("Build the API 4 navigation overlay with build_navigation.py first")
    # Update only the isolated A5 regular system image, retaining A4 and SD data.
    patch = BUILD / "navigation-patch.debugfs"
    patch.write_text(f"rm /app/MK500Controls.apk\nwrite {navigation} /app/MK500Controls.apk\n"
                     "set_inode_field /app/MK500Controls.apk mode 0100644\n"
                     "set_inode_field /app/MK500Controls.apk uid 0\n"
                     "set_inode_field /app/MK500Controls.apk gid 0\n")
    run(["debugfs", "-w", "-f", patch, system], OUTPUT / "navigation-system-patch.log")
    exported = BUILD / "navigation-from-system.apk"
    if exported.exists():
        exported.unlink()
    run(["debugfs", "-R", f"dump /app/MK500Controls.apk {exported}", system], OUTPUT / "navigation-system-readback.log")
    if digest(exported) != digest(navigation):
        raise RuntimeError("The system image did not preserve the navigation APK")
    run(["e2fsck", "-fn", system], OUTPUT / "system.ext2-fsck.log")
    report = {"revision": GUI_REVISION, "source": baseline["source"], "android_version": "1.6", "android_api": 4,
              "init": baseline["init"], "system": {"file": "system.ext2", "bytes": system.stat().st_size, "sha256": digest(system), "mount": "read-only"},
              "data_seed": {"file": "data.ext2", "bytes": data.stat().st_size, "sha256": digest(data), "mount": "read-write", "mutable": True},
              "removed_apps": ["Phone", "Mms", "OpenWnn", "PinyinIME"], "active_input_method": "LatinIME",
              "navigation_APK_sha256": digest(navigation),
              "filesystem_checks_passed": True, "physical_SD_or_Flash_modified": False}
    (OUTPUT / "android-images.json").write_text(json.dumps(report, indent=2) + "\n")


def bootstrap():
    BUILD.mkdir(parents=True, exist_ok=True)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    prepare_images()
    images = json.loads((OUTPUT / "android-images.json").read_text())
    source = (PROJECT / "stage1/bootstrap.c").read_text()
    source = source.replace("ANDROID16_INIT_RUN", "ANDROID16_GUI_RUN").replace("A4", GUI_REVISION)
    # Reading loop-backed images must not dirty FAT access timestamps.
    source = source.replace('"vfat",6,"utf8,umask=022"', '"vfat",6|1024|2048,"utf8,umask=022"')
    sync_anchor = 'sc(__NR_sync,0,0,0,0,0,0);return result;'
    if source.count(sync_anchor) != 1:
        raise RuntimeError("The diagnostic sync derivation anchor changed")
    # A global sync while loop/ext2 and FAT are writing can stall startup.
    # Explicit log requests and clean shutdown flush after taking a snapshot.
    source = source.replace(sync_anchor, 'return result;')
    source = source.replace('probe_mode?KIT"/android-init.log":KIT"/android-stage0.log"', 'probe_mode==3?KIT"/android-input.log":probe_mode==2?KIT"/android-return.log":probe_mode?KIT"/android-gui.log":KIT"/android-stage0.log"')
    source = source.replace('#include "expected_storage.h"', '#include "expected_storage.h"\nstatic int set_property(const char *name,const char *value);')
    reset_before = '{save_logs();copy(status_line,"Returning to factory CE5...");screen();clean_mounts();sc(__NR_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,LINUX_REBOOT_CMD_RESTART,0,0,0);}'
    reset_after = '''{
    int result;save_logs();copy(status_line,"Returning to factory CE5...");screen();
    if(sc(__NR_getpid,0,0,0,0,0,0)!=1) {set_property("sys.mk500.shutdown","1");return;}
    result=clean_mounts();if(result) {copy(status_line,"SD unmount failed. See logs.");screen();return;}
    sc(__NR_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,LINUX_REBOOT_CMD_RESTART,0,0,0);
}'''
    if reset_before not in source:
        raise RuntimeError("The A4 reset derivation anchor changed")
    source = source.replace(reset_before, reset_after)
    source = source.replace("void init_main(unsigned long *stack)", '#include "gui_storage.h"\n#include "gui_logic.h"\n\nvoid init_main(unsigned long *stack)')
    storage_anchor = 'trace("SD FAT mounted\\n");save_logs();'
    if storage_anchor not in source:
        raise RuntimeError("The storage measurement derivation anchor changed")
    source = source.replace(storage_anchor, storage_anchor + 'gui_storage_benchmark();')
    source = source.replace('&& contains(commandline,"mk500.test=headless")', '&& (contains(commandline,"mk500.test=headless") || contains(commandline,"mk500.test=sf") || contains(commandline,"mk500.test=gui"))')
    anchor = '    if(stack[0]>1 && equal((const char *)stack[2],"--probe")) {probe();return;}'
    if anchor not in source:
        raise RuntimeError("The A4 bootstrap derivation anchor changed")
    source = source.replace(anchor, anchor + '\n    if(stack[0]>1 && equal((const char *)stack[2],"--monitor")) {gui_monitor();return;}\n    if(stack[0]>1 && equal((const char *)stack[2],"--return")) {gui_return();return;}\n    if(stack[0]>1 && equal((const char *)stack[2],"--input")) {gui_input();return;}')
    (BUILD / "bootstrap.c").write_text(source)
    (OUTPUT / "bootstrap.generated.c").write_text(source)
    for file in (PROJECT / "stage2/gui_logic.h", PROJECT / "stage2/gui_input.h", PROJECT / "stage2/gui_storage.h", PROJECT / "stage2/gui_browser.h", PROJECT / "stage2/mk500-enter.h", PROJECT / "bringup/calibration.c", PROJECT / "bringup/calibration.h",
                 PROJECT / "bringup/start.S", PROJECT / "build/font8x8.h", PROJECT.parent / "loader/image.c", PROJECT.parent / "loader/image.h"):
        shutil.copyfile(file, BUILD / file.name)
    shutil.copytree(PROJECT / "bringup/include", BUILD / "include", dirs_exist_ok=True)
    (BUILD / "expected_storage.h").write_text(f'#define MK500_SYSTEM_IMAGE_BYTES {images["system"]["bytes"]}u\n#define MK500_DATA_IMAGE_BYTES {images["data_seed"]["bytes"]}u\nstatic const unsigned char mk500AndroidInitSha256[32]={{' + ",".join(f"0x{x:02x}" for x in bytes.fromhex(images["init"]["sha256"])) + "};\n")
    run([str(TOOLCHAIN) + "gcc", "-mcpu=xscale", "-marm", "-mfloat-abi=soft", "-Os", "-fomit-frame-pointer", "-fno-builtin",
         "-ffreestanding", "-ffunction-sections", "-fdata-sections", "-static", "-nostdlib", "-Wall", "-Wextra", "-Werror",
         f"-I{BUILD / 'include'}", f"-I{WORK / 'headers/include'}", f"-I{BUILD}", BUILD / "bootstrap.c", BUILD / "calibration.c",
         BUILD / "image.c", BUILD / "start.S", "-Wl,-e,_start", "-Wl,--build-id=none", "-Wl,--gc-sections", "-lgcc", "-o", BUILD / "mk500-stage0"], OUTPUT / "bootstrap-build.log")
    shutil.copyfile(BUILD / "mk500-stage0", OUTPUT / "mk500-stage0")
    shutil.copyfile(WORK / "stage1/stock-ramdisk/init", OUTPUT / "android-init")
    entries = [f"dir {path} {mode} 0 0" for path, mode in (("/dev", "0755"), ("/dev/input", "0755"), ("/dev/graphics", "0755"),
        ("/dev/pts", "0755"), ("/proc", "0555"), ("/sys", "0555"), ("/sd", "0755"), ("/system", "0755"), ("/data", "0755"), ("/sbin", "0755"), ("/tmp", "01777"))]
    for path, kind, major, minor in (("console", "c", 5, 1), ("null", "c", 1, 3), ("zero", "c", 1, 5), ("tty0", "c", 4, 0),
        ("fb0", "c", 29, 0), ("graphics/fb0", "c", 29, 0), ("input/event0", "c", 13, 64), ("loop0", "b", 7, 0), ("loop1", "b", 7, 1), ("mmcblk0", "b", 179, 0), ("mmcblk0p1", "b", 179, 1)):
        entries.append(f"nod /dev/{path} 0600 0 0 {kind} {major} {minor}")
    entries += [f"file /init {BUILD / 'mk500-stage0'} 0755 0 0", f"file /sbin/mk500-stage0 {BUILD / 'mk500-stage0'} 0755 0 0",
                f"file /sbin/android-init {WORK / 'stage1/stock-ramdisk/init'} 0755 0 0"]
    for file in ("init.rc", "init.mk500.rc", "default.prop"):
        shutil.copyfile(PROJECT / "stage2" / file, BUILD / file)
        entries.append(f"file /{file} {BUILD / file} 0644 0 0")
    (BUILD / "initramfs.list").write_text("\n".join(entries) + "\n")
    print(json.dumps({"bootstrap_bytes": (BUILD / "mk500-stage0").stat().st_size, "bootstrap_sha256": digest(BUILD / "mk500-stage0"), "stage": str(STAGE)}), flush=True)


def kernel(profile, jobs):
    tree = WORK / ("gui-validation-kernel" if profile == "validation" else "gui-mk500-kernel")
    if not tree.exists():
        run(["git", "-C", WORK / "kernel", "worktree", "add", "--detach", tree, COMMIT], OUTPUT / f"{profile}-worktree.log")
    if subprocess.check_output(["git", "-C", str(tree), "rev-parse", "HEAD"], text=True).strip() != COMMIT:
        raise RuntimeError("Unexpected GUI kernel commit")
    shutil.copyfile(PROJECT / "stage2/mk500-mains.c", tree / "drivers/power/mk500-mains.c")
    power_makefile = tree / "drivers/power/Makefile"
    if "CONFIG_MK500_MAINS" not in power_makefile.read_text():
        power_makefile.write_text(power_makefile.read_text() + "\nobj-$(CONFIG_MK500_MAINS) += mk500-mains.o\n")
    power_kconfig = tree / "drivers/power/Kconfig"
    if "config MK500_MAINS" not in power_kconfig.read_text():
        power_kconfig.write_text(power_kconfig.read_text() + '\nconfig MK500_MAINS\n\tbool "External power for a stationary MK500"\n\tdepends on POWER_SUPPLY\n')
    if profile == "mk500":
        run(["python3", PROJECT / "tools/prepare_kernel.py", "--kernel", tree, "--project", PROJECT, "--build-dir", OUTPUT], OUTPUT / "mk500-prepare.log")
        for name in ("mk500-enter.c", "mk500-enter.h"):
            shutil.copyfile(PROJECT / "stage2" / name, tree / "drivers/input/misc" / name)
        enter_makefile = tree / "drivers/input/misc/Makefile"
        if "CONFIG_INPUT_MK500_ENTER" not in enter_makefile.read_text():
            enter_makefile.write_text(enter_makefile.read_text() + "\nobj-$(CONFIG_INPUT_MK500_ENTER) += mk500-enter.o\n")
        enter_kconfig = tree / "drivers/input/misc/Kconfig"
        if "config INPUT_MK500_ENTER" not in enter_kconfig.read_text():
            enter_kconfig.write_text(enter_kconfig.read_text() + '\nconfig INPUT_MK500_ENTER\n\tbool "Symbol MK500 physical Enter key"\n\tdepends on MACH_SYMBOL_MK500 && INPUT_MISC\n')
        # Derive the GUI board from A3 without changing the archived baseline.
        board = tree / "arch/arm/mach-pxa/symbol-mk500.c"
        board_source = board.read_text()
        board_anchor = 'static struct platform_device mk500_touch = { .name = "mk500-touch", .id = -1 };'
        register_anchor = "    platform_device_register(&mk500_touch);"
        if board_anchor not in board_source or register_anchor not in board_source:
            raise RuntimeError("The A3 board Enter derivation anchor changed")
        board_source = board_source.replace(board_anchor, board_anchor + '\nstatic struct platform_device mk500_enter = { .name = "mk500-enter", .id = -1 };')
        board_source = board_source.replace(register_anchor, register_anchor + "\n    platform_device_register(&mk500_enter);")
        board_source = board_source.replace("touchscreen and removable SD only", "touchscreen, Enter and removable SD")
        board.write_text(board_source)
        shutil.copyfile(board, OUTPUT / "symbol-mk500-gui.c")
        fb = tree / "drivers/video/mk500fb.c"
        source = fb.read_text().replace("#include <linux/delay.h>", "#include <linux/delay.h>\n#include <asm/div64.h>")
        anchor = "    info->var.width = info->var.height = -1;"
        additions = '''
    /* Report the inherited timings; no LCD register programming changes. */
    {
        u32 l = p->hw.cccr & 31u;
        u32 rate = (l * 13000000u) / (l <= 7 ? 1 : l <= 16 ? 2 : 4);
        u64 period = 2ull * ((p->hw.lccr[3] & 255u) + 1u) * 1000000000000ull;
        if (!rate) { rc = -EINVAL; goto fail; }
        do_div(period, rate);
        info->var.pixclock = period;
        info->var.hsync_len = ((p->hw.lccr[1] >> 10) & 63u) + 1u;
        info->var.right_margin = ((p->hw.lccr[1] >> 16) & 255u) + 1u;
        info->var.left_margin = ((p->hw.lccr[1] >> 24) & 255u) + 1u;
        info->var.vsync_len = ((p->hw.lccr[2] >> 10) & 63u) + 1u;
        info->var.lower_margin = (p->hw.lccr[2] >> 16) & 255u;
        info->var.upper_margin = (p->hw.lccr[2] >> 24) & 255u;
    }
'''
        if anchor not in source:
            raise RuntimeError("Framebuffer metadata patch anchor changed")
        fb.write_text(source.replace(anchor, anchor + additions))
        shutil.copyfile(fb, OUTPUT / "mk500fb-gui.c")
        configs = [PROJECT / "product/mk500-bringup.config", PROJECT / "product/mk500-gui.config"]
    else:
        makefile = tree / "Makefile"
        if "MK500_HOST_COMPAT" not in makefile.read_text():
            makefile.write_text(makefile.read_text().replace("KBUILD_CPPFLAGS :=", "# MK500_HOST_COMPAT\nHOSTCFLAGS += -fcommon\nKBUILD_CPPFLAGS :=", 1))
        perl = tree / "kernel/timeconst.pl"
        perl.write_text(perl.read_text().replace("defined(@val)", "@val"))
        shutil.copyfile(PROJECT / "stage2/validation-fb.c", tree / "drivers/video/mk500-validation-fb.c")
        shared.insert_once(tree / "drivers/video/Makefile", "CONFIG_FB_MK500_VALIDATION", "obj-$(CONFIG_FB_MK500_VALIDATION) += mk500-validation-fb.o") if hasattr(shared, "insert_once") else None
        mf = tree / "drivers/video/Makefile"
        if "CONFIG_FB_MK500_VALIDATION" not in mf.read_text():
            mf.write_text(mf.read_text() + "\nobj-$(CONFIG_FB_MK500_VALIDATION) += mk500-validation-fb.o\n")
        kc = tree / "drivers/video/Kconfig"
        if "config FB_MK500_VALIDATION" not in kc.read_text():
            kc.write_text(kc.read_text().replace("config FB_VIRTUAL", '''config FB_MK500_VALIDATION
    bool "Single-buffer framebuffer for MK500 GUI userspace tests"
    depends on FB
    select FB_CFB_FILLRECT
    select FB_CFB_COPYAREA
    select FB_CFB_IMAGEBLIT

config FB_VIRTUAL''', 1))
        extra = BUILD / "validation-extra.config"
        extra.write_text('CONFIG_LOCALVERSION="-android-gui-validation"\nCONFIG_ARM_THUMB=y\nCONFIG_INPUT=y\nCONFIG_INPUT_MISC=y\nCONFIG_INPUT_UINPUT=y\nCONFIG_FB=y\nCONFIG_FB_MK500_VALIDATION=y\nCONFIG_VT=y\nCONFIG_VT_CONSOLE=y\nCONFIG_FRAMEBUFFER_CONSOLE=y\nCONFIG_FONT_8x8=y\nCONFIG_FONT_8x16=n\nCONFIG_RTC_CLASS=y\nCONFIG_RTC_DRV_PL031=y\nCONFIG_RTC_INTF_DEV=y\nCONFIG_RTC_INTF_ALARM=y\nCONFIG_PM=y\nCONFIG_WAKELOCK=y\nCONFIG_USER_WAKELOCK=y\nCONFIG_HIGH_RES_TIMERS=y\nCONFIG_CGROUPS=y\nCONFIG_GROUP_SCHED=y\nCONFIG_FAIR_GROUP_SCHED=y\nCONFIG_CGROUP_SCHED=y\n')
        extra.write_text(extra.read_text() + "CONFIG_INPUT_EVDEV=y\nCONFIG_POWER_SUPPLY=y\nCONFIG_MK500_MAINS=y\nCONFIG_INOTIFY=y\nCONFIG_INOTIFY_USER=y\n")
        configs = [PROJECT / "product/init-validation.config", extra]
    shared.BUILD = BUILD
    config = BUILD / f"{profile}.config"
    requested = shared.merge_config(configs)
    config_changed = not config.exists() or config.read_text() != requested
    if config_changed:
        config.write_text(requested)
    common = ["make", "-C", tree, "ARCH=arm", f"CROSS_COMPILE={TOOLCHAIN}"]
    if config_changed or not (tree / ".config").exists():
        run(common + [f"KCONFIG_ALLCONFIG={config}", "allnoconfig"], OUTPUT / f"{profile}-config.log")
    actual = (tree / ".config").read_text()
    for symbol in ("AEABI", "ARM_THUMB", "INPUT_EVDEV", "INPUT_UINPUT", "INOTIFY", "INOTIFY_USER", "POWER_SUPPLY", "MK500_MAINS", "BLK_DEV_LOOP", "EXT2_FS", "VFAT_FS", "RTC_INTF_ALARM", "ANDROID_BINDER_IPC", "FB", "CGROUP_SCHED"):
        if f"CONFIG_{symbol}=y\n" not in actual:
            raise RuntimeError(f"A5 required kernel feature is not enabled: {symbol}")
    if profile == "mk500" and "CONFIG_INPUT_MK500_ENTER=y\n" not in actual:
        raise RuntimeError("The MK500 physical Enter driver is not enabled")
    run(common + [f"-j{jobs}", "zImage"], OUTPUT / f"{profile}-kernel-build.log")
    target = OUTPUT if profile == "mk500" else OUTPUT / "validation"
    target.mkdir(parents=True, exist_ok=True)
    for source, name in ((tree / "arch/arm/boot/zImage", "kernel.zImage"), (tree / ".config", "kernel.config"), (tree / "System.map", "System.map"), (tree / "usr/initramfs_data.cpio.gz", "initramfs.cpio.gz")):
        shutil.copyfile(source, target / name)
    print(json.dumps({"profile": profile, "kernel_bytes": (target / "kernel.zImage").stat().st_size, "kernel_sha256": digest(target / "kernel.zImage")}), flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile", choices=("bootstrap", "validation", "mk500"), required=True)
    parser.add_argument("--jobs", type=int, default=6)
    args = parser.parse_args()
    if args.profile == "bootstrap":
        bootstrap()
    else:
        kernel(args.profile, args.jobs)


if __name__ == "__main__":
    main()
