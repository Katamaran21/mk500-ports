#!/usr/bin/env python3
"""Package the real-device Linux test separately from the working CE6 kit."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import shutil
import sys
import zipfile
from record_calibration_validation import EXPECTED_OUTPUT

ANDROID = Path(__file__).resolve().parents[1]
PROJECT = ANDROID.parent
REVISION = "A3"
PREVIOUS_KERNEL = "dac0d918d59e0e97ad02b22dd0034b541da1baa86f8e50124193470b913d0579"
sys.path.insert(0, str(PROJECT / "tools/.test-deps"))
import pefile

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def verified_ce6(root):
    manifest = root / "manifest.json"
    m = json.loads(manifest.read_text(encoding="utf-8-sig"))
    result = {"manifest.json": digest(manifest)}
    for item in m["files"]:
        path = root / item["file"]
        if not path.is_file() or path.stat().st_size != item["bytes"] or digest(path) != item["sha256"]:
            raise RuntimeError(f"The working CE6 file differs: {path}")
        result[item["file"]] = item["sha256"]
    return result

def check_pe(path):
    pe = pefile.PE(str(path))
    if pe.FILE_HEADER.Machine != 0x1c2 or pe.OPTIONAL_HEADER.Subsystem != 9 or pe.OPTIONAL_HEADER.MajorSubsystemVersion != 5:
        raise RuntimeError(f"Not a CE5 ARM executable: {path}")
    names, ordinals = [], []
    for group in pe.DIRECTORY_ENTRY_IMPORT:
        if group.dll.lower() != b"coredll.dll":
            raise RuntimeError(f"Unexpected DLL import in {path}")
        for item in group.imports:
            if item.name: names.append(item.name.decode())
            else: ordinals.append(item.ordinal)
    allowed = {"GetLastError", "CloseHandle", "CreateFileW", "FlushFileBuffers", "GetFileSize", "GetModuleFileNameW",
        "GetSystemMetrics", "GetVersionExW", "GlobalMemoryStatus", "MessageBoxW", "MultiByteToWideChar",
        "OutputDebugStringW", "ReadFile", "VirtualAlloc", "VirtualFree", "WriteFile", "lstrcpyW", "lstrcmpiW",
        "wsprintfW", "wcscpy", "memcpy", "memset"}
    if set(names) - allowed or set(ordinals) - {1486,1487,630,611,560,1161,1162,1765}:
        raise RuntimeError(f"Unexpected loader imports: {names} / {ordinals}")
    return {"machine":"ARM/Thumb interworking", "subsystem":"Windows CE 5.00", "names":sorted(names), "ordinals":sorted(ordinals)}

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--sd-root", type=Path)
    a = p.parse_args()
    if a.sd_root and not a.sd_root.is_dir():
        raise RuntimeError("SD root is unavailable")
    flash_before = digest(PROJECT / "flash.bin")
    if flash_before != "b4d42c0cd72c8deff9b020667493bd677cacb20612a2755d4ba01f09e9a5e476":
        raise RuntimeError("The original Flash dump differs from the saved baseline")
    ce6_before = verified_ce6(PROJECT / "MK500_RUN")
    sd_ce6_before = verified_ce6(a.sd_root / "MK500_RUN") if a.sd_root else None
    binding = json.loads((ANDROID / "build/kernel-binding.json").read_text())
    validation = json.loads((ANDROID / "build/loader-validation.json").read_text())
    if digest(ANDROID / "build/kernel.zImage") != binding["sha256"]:
        raise RuntimeError("Kernel differs from its loader binding")
    if not validation["passed"] or validation["kernel_sha256"] != binding["sha256"]:
        raise RuntimeError("Current Linux kernel has not passed ARM relocation validation")
    if digest(ANDROID / "build/loader/ANDROID.EXE") != validation["loader_sha256"]:
        raise RuntimeError("ANDROID.EXE changed after validation")
    if digest(ANDROID / "build/loader/ANDCHECK.EXE") != validation.get("check_loader_sha256"):
        raise RuntimeError("ANDCHECK.EXE changed after validation")
    calibration = json.loads((ANDROID / "build/calibration-validation.json").read_text())
    if not calibration["passed"] or calibration["revision"] != REVISION or calibration["cases"] != 15:
        raise RuntimeError("The A3 calibration validation did not pass")
    if calibration["kernel_sha256"] != binding["sha256"] or not calibration["kernel_embedded_init_matches"]:
        raise RuntimeError("Calibration validation belongs to a different kernel")
    for file, key in (("kernel.config", "kernel_config_sha256"), ("System.map", "system_map_sha256"),
                      ("linux-test-init", "init_sha256"), ("init-selftest.log", "test_log_sha256")):
        if digest(ANDROID / "build" / file) != calibration[key]:
            raise RuntimeError(f"Calibration validation is stale: {file}")
    for source in calibration["sources"]:
        if digest(ANDROID / source["file"]) != source["sha256"]:
            raise RuntimeError(f"Calibration source changed after validation: {source['file']}")
    cfg = (ANDROID / "build/kernel.config").read_text()
    if 'CONFIG_LOCALVERSION="-mk500-sd-a3"' not in cfg:
        raise RuntimeError("The package requires the A3 kernel")
    for feature in ("MTD", "DEVMEM", "DEVKMEM", "MODULES", "KEXEC", "SUSPEND"):
        if f"# CONFIG_{feature} is not set" not in cfg:
            raise RuntimeError(f"Kernel storage/boot policy differs: {feature}")
    for feature in ("MACH_SYMBOL_MK500", "CPU_XSCALE", "AEABI", "FB_MK500", "TOUCHSCREEN_MK500", "MMC_PXA", "ASHMEM", "ANDROID_BINDER_IPC"):
        if f"CONFIG_{feature}=y" not in cfg:
            raise RuntimeError(f"Required MK500 kernel feature missing: {feature}")
    if (ANDROID / "build/init-selftest.log").read_text() != EXPECTED_OUTPUT:
        raise RuntimeError("ARMv5 calibration self-test did not pass")
    previous = json.loads((PROJECT / "reports/mk500-linux-a2-real-hardware.json").read_text())
    archive = ANDROID / "images/linux-hardware-boot-a2-dac0d918"
    if previous["kernel_sha256"] != PREVIOUS_KERNEL:
        raise RuntimeError("Unexpected A2 hardware baseline")
    for item in previous["files"]:
        if digest(archive / item["file"]) != item["sha256"]:
            raise RuntimeError(f"The saved A2 evidence differs: {item['file']}")
    touch_driver = "kernel-overlay/drivers/input/touchscreen/mk500ts.c"
    registration = json.loads((ANDROID / "build/input-registration-validation.json").read_text())
    if not registration["passed"] or registration["revision"] != REVISION or registration["cases"] != 2:
        raise RuntimeError("The legacy input registration regression did not pass")
    if registration["kernel_sha256"] != binding["sha256"] or registration["touch_driver_sha256"] != digest(ANDROID/touch_driver):
        raise RuntimeError("Input registration validation belongs to another kernel or driver")
    if not registration["baseline_A2_zero_coordinates_reproduced"] or not registration["current_X_Y_and_pen_delivered"]:
        raise RuntimeError("The coordinate event regression did not pass")
    if not registration["hardware_access_unchanged_from_A2"]:
        raise RuntimeError("The coordinate fix unexpectedly changes hardware access")
    for file, key in (("input-registration-test", "test_binary_sha256"),
                      ("input-registration-selftest.log", "test_log_sha256"),
                      ("input-registration-test.c", "test_source_sha256")):
        if digest(ANDROID / "build" / file) != registration[key]:
            raise RuntimeError(f"Input registration validation is stale: {file}")
    with zipfile.ZipFile(archive / "source-snapshot.zip") as saved:
        if hashlib.sha256(saved.read("android16/" + touch_driver)).hexdigest() != registration["previous_A2_touch_driver_sha256"]:
            raise RuntimeError("Input regression uses a different A2 baseline")
    mapping = (ANDROID / "build/System.map").read_text()
    end = int(re.search(r"^([0-9a-fA-F]+) B _end$",mapping,re.M)[1],16)
    if end >= 0xc1000000:
        raise RuntimeError("Decompressed Linux kernel reaches loader control memory")
    kit = PROJECT / "ANDROID16_RUN"
    runtime_names = ("andboot.log", "linux-kernel.log", "linux-test.log", "touch-calibration.log", "touch-calibration.txt")
    runtime_logs = {}
    for target in (kit, a.sd_root / "ANDROID16_RUN" if a.sd_root else None):
        if target:
            for name in runtime_names:
                path = target / name
                if path.is_file(): runtime_logs[path] = digest(path)
    kit.mkdir(exist_ok=True)
    payload = {"ANDROID.EXE":ANDROID/"build/loader/ANDROID.EXE", "ANDCHECK.EXE":ANDROID/"build/loader/ANDCHECK.EXE",
        "kernel.zImage":ANDROID/"build/kernel.zImage", "README.txt":ANDROID/"docs/REAL-DEVICE-A3.txt",
        "loader-validation.json":ANDROID/"build/loader-validation.json", "kernel.config":ANDROID/"build/kernel.config",
        "source-lock.json":ANDROID/"build/source-lock.json", "calibration-validation.json":ANDROID/"build/calibration-validation.json",
        "init-selftest.log":ANDROID/"build/init-selftest.log",
        "input-registration-validation.json":ANDROID/"build/input-registration-validation.json",
        "input-registration-selftest.log":ANDROID/"build/input-registration-selftest.log"}
    pe_imports = {name:check_pe(payload[name]) for name in ("ANDROID.EXE", "ANDCHECK.EXE")}
    for name,source in payload.items(): shutil.copyfile(source,kit/name)
    kernel_source = Path(r"\\wsl.localhost\Ubuntu\home\unix\mk500-android16\kernel")
    shutil.copyfile(kernel_source/"COPYING",kit/"GPL-2.0.txt")
    with zipfile.ZipFile(kit/"source-snapshot.zip","w",compression=zipfile.ZIP_DEFLATED) as z:
        for folder in ("shared","kernel-overlay","loader","bringup","tools","docs","product"):
            for source in (ANDROID/folder).rglob("*"):
                if source.is_file() and "__pycache__" not in source.parts: z.write(source,"android16/"+source.relative_to(ANDROID).as_posix())
        for name in ("image.h","image.c","trampoline.s"):
            z.write(PROJECT/"loader"/name,"loader/"+name)
        z.write(ANDROID/"README.md","android16/README.md")
        z.write(ANDROID/"build/source-lock.json","android16/build/source-lock.json")
        z.write(ANDROID/"build/font8x8.h","android16/build/font8x8.h")
        z.write(ANDROID/"build/input-registration-test.c","android16/build/input-registration-test.c")
    files = [{"file":f.name,"bytes":f.stat().st_size,"sha256":digest(f)} for f in sorted(kit.iterdir())
             if f.is_file() and f.name in set(payload)|{"GPL-2.0.txt","source-snapshot.zip"}]
    manifest = {"target":"Real Symbol MK500, factory CE5 / PXA270 / 64 MiB RAM / WM9713 / no Wi-Fi",
        "revision":"Linux hardware bring-up A3", "android_desktop_included":False,
        "hardware_boot_validated":False,"hardware_drivers_validated":False,
        "hardware_touch_calibration_validated":False,
        "previous_hardware_test":{"revision":"A2","kernel_sha256":PREVIOUS_KERNEL,
            "CE5_to_Linux_boot_confirmed":previous["CE5_to_Linux_boot_confirmed"],
            "framebuffer_confirmed":previous["framebuffer_confirmed"],
            "SD_FAT_mount_and_log_writes_confirmed":previous["SD_FAT_mount_and_log_writes_confirmed"],
            "basic_touch_events_reported":previous["basic_touch_events_reported"],
            "touch_calibration_confirmed":previous["touch_calibration_confirmed"],
            "Linux_free_RAM_KiB":previous["Linux_free_RAM_KiB"],"archive":str(archive)},
        "calibration":{"stable_window_samples":7,"settle_ms":60,"release_debounce_ms":80,
            "median_coordinates":True,"maximum_residual_px":12,"diagnostic_log":"touch-calibration.log",
            "EV_ABS_declared":True,"coordinate_event_capabilities_checked":True,
            "hardware_access_unchanged_from_A2":True,"touch_driver_sha256":digest(ANDROID/touch_driver)},
        "created_utc":datetime.now(timezone.utc).isoformat(),"kernel":binding,
        "launch":"Manual EXE from factory CE5 on removable SD", "internal_flash":"Not registered; no Flash writing API or MTD",
        "sd_partition_changes":False,"ce6_kit_changes":False,
        "RAM":{"installed_MiB":64,"Linux_MiB":62,"LCD_reserved_MiB":2,"runtime_free_RAM_measured":False},
        "validation":{"native_relocation_simulations":102,"compiled_ARM_mover":True,"ARMv5_calibration_math":True,
                      "ARMv5_calibration_state_machine_cases":calibration["cases"],"kernel_embedded_init_matches":True,
                      "legacy_input_registration_cases":registration["cases"],
                      "initial_CE5_MMU_switch_validated_on_hardware":False},
        "PE_imports":pe_imports,"files":files}
    (kit/"manifest.json").write_text(json.dumps(manifest,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    sd_target = None
    if a.sd_root:
        sd_target = a.sd_root/"ANDROID16_RUN"
        sd_target.mkdir(exist_ok=True)
        for name in [x["file"] for x in files]+["manifest.json"]:
            shutil.copyfile(kit/name,sd_target/name)
            if digest(kit/name) != digest(sd_target/name): raise RuntimeError(f"SD copy verification failed: {name}")
    if digest(PROJECT/"flash.bin") != flash_before or verified_ce6(PROJECT/"MK500_RUN") != ce6_before:
        raise RuntimeError("The original Flash dump or working CE6 kit changed during packaging")
    if a.sd_root and verified_ce6(a.sd_root/"MK500_RUN") != sd_ce6_before:
        raise RuntimeError("The working CE6 files on SD changed during packaging")
    for path, saved_digest in runtime_logs.items():
        if digest(path) != saved_digest:
            raise RuntimeError(f"A runtime log changed during packaging: {path}")
    for item in files:
        if digest(kit/item["file"]) != item["sha256"]:
            raise RuntimeError(f"Local copy verification failed: {item['file']}")
    report = {"passed":True,"kit":str(kit),"sd_kit":str(sd_target) if sd_target else None,
        "total_bytes":sum(x["bytes"] for x in files)+(kit/"manifest.json").stat().st_size,
        "kernel_sha256":binding["sha256"],"all_copied_files_verified":True if sd_target else None,
        "original_flash_dump_sha256":flash_before,"original_flash_dump_unchanged":True,
        "working_CE6_unchanged":True,"working_CE6_on_SD_unchanged":True if a.sd_root else None,
        "revision":REVISION,"calibration_test_cases":calibration["cases"],
        "input_registration_test_cases":registration["cases"],
        "runtime_logs_preserved":True,"previous_A1_archived":(ANDROID/"images/linux-hardware-boot-a1-d3da1781").is_dir(),
        "previous_A2_archived":True,
        "hardware_touch_calibration_validated":False,
        "full_Android_ready":False,"Linux_hardware_test_ready":True}
    (PROJECT/"reports/mk500-android16-linux-a3-package.json").write_text(json.dumps(report,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    print(json.dumps(report,ensure_ascii=False,indent=2))

if __name__=="__main__": main()
