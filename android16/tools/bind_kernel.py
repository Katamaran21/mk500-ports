#!/usr/bin/env python3
from pathlib import Path
import argparse
import hashlib
import json
import struct

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("--build-dir", type=Path, default=root / "build")
parser.add_argument("--profile", choices=("bringup", "init", "gui"), default="bringup")
args = parser.parse_args()
build = args.build_dir.resolve()
kernel = build / "kernel.zImage"
data = kernel.read_bytes()
if not 64 <= len(data) <= 8 * 1024 * 1024:
    raise RuntimeError("Linux zImage is outside the loader size limit")
magic, start, end = struct.unpack_from("<III", data, 0x24)
if magic != 0x016f2818 or end <= start or end - start > len(data):
    raise RuntimeError("Invalid ARM zImage header")
digest = hashlib.sha256(data).digest()
out = build / "loader"
out.mkdir(parents=True, exist_ok=True)
header = "/* Bound to the exact MK500 Linux test kernel. */\n#define MK500_EXPECTED_KERNEL_BYTES " + str(len(data)) + "u\nstatic const unsigned char mk500ExpectedKernelSha256[32] = {" + ",".join(f"0x{x:02x}" for x in digest) + "};\n"
if args.profile in ("init", "gui"):
    images = json.loads((build / "android-images.json").read_text())
    header += "#define MK500_ANDROID_INIT_STAGE 1\n"
    header += f'#define MK500_EXPECTED_SYSTEM_BYTES {images["system"]["bytes"]}u\n'
    header += f'#define MK500_EXPECTED_DATA_BYTES {images["data_seed"]["bytes"]}u\n'
    strings = {"MK500_BOOT_KIT_NAME": "ANDROID16_INIT_RUN",
        "MK500_BOOT_PATH_MESSAGE": "Run from \\Storage Card\\ANDROID16_INIT_RUN. The loader writes its log only to SD.",
        "MK500_BOOT_LOG_HEADER": "ANDBOOT A4: Symbol MK500 / PXA270 / CE5 -> Android 1.6 init\r\n",
        "MK500_BOOT_IMAGE_KIND": "image_kind=Android 1.6 init PID1 + SD loop/ext2 system/data; framework pending\r\n",
        "MK500_BOOT_CONFIRM_MESSAGE": "Start Android 1.6 init with /system and /data on SD?\r\n\r\nThe current CE5 RAM session ends.\r\nFactory firmware stays unchanged. Reset returns to CE5.\r\n\r\nThis test checks Android init and SD storage. The Android home screen comes later."}
    if args.profile == "gui":
        header += "#define MK500_ANDROID_GUI_STAGE 1\n"
        strings = {"MK500_BOOT_KIT_NAME": "ANDROID16_GUI_RUN",
            "MK500_BOOT_PATH_MESSAGE": "Run from \\Storage Card\\ANDROID16_GUI_RUN.",
            "MK500_BOOT_LOG_HEADER": "ANDBOOT A5: Symbol MK500 / PXA270 / CE5 -> Android 1.6 GUI\r\n",
            "MK500_BOOT_IMAGE_KIND": "image_kind=Android 1.6 Launcher + calibrated touch/navigation; SD loop/ext2; real hardware GUI test pending\r\n",
            "MK500_BOOT_CONFIRM_MESSAGE": "Start Android 1.6 from SD?\r\n\r\nThe current CE5 session ends. Factory firmware stays unchanged.\r\n\r\nM opens Home / Back / Menu. Hold CE5 in that menu to save SD and return."}
    header += "".join(f"#define {name} L{json.dumps(text)}\n" for name, text in strings.items())
(out / "expected_kernel.h").write_text(header)
report = {"bytes": len(data), "sha256": digest.hex(), "zimage_start": start, "zimage_end": end, "entry_pa": "A0008000", "machine_id": 49005}
(build / "kernel-binding.json").write_text(json.dumps(report, indent=2) + "\n")
print(json.dumps(report))
