"""Pin the hardware loader to the exact unmodified MK500 CE6 image."""
from pathlib import Path
import hashlib
import json
import sys
from inspect_images import inspect_bin, inspect_flash

root = Path(__file__).resolve().parent.parent
source = root / "ce6/OSDesigns/MK500RAM/RelDir/SYMBOLMK500_ARMV4I_Retail/nk.bin"
raw = source.read_bytes()
if not raw.startswith(b"B000FF\n"):
    raise SystemExit("Not a BIN image")
info = inspect_bin(raw)
if info["image_start"] != "0x8C100000" or info["entry"] != "0x8C101000" or info["trailing_bytes"]:
    raise SystemExit("Not the unmodified MK500 hardware image")
if len(raw) > 20 * 1024 * 1024 or info["image_length"] > 20 * 1024 * 1024 or info["record_count"] > 256:
    raise SystemExit("Image exceeds the CEBOOT streaming loader limits")
flat = bytearray(info["image_length"])
for record in info["records"]:
    dest = int(record["address"], 16) - 0x8C100000
    begin = int(record["file_offset"], 16)
    flat[dest:dest+record["length"]] = raw[begin:begin+record["length"]]
rom = inspect_flash(flat, 0x8C100000)["rom_images"][0]
required = {"nk.exe", "kernel.dll", "gwes.dll", "ddi_hflat.dll", "touch.dll", "ce6start.exe",
            "explorer.exe", "xplorer.exe", "mk500diag.exe", "mk500_sdhc.dll", "mk500_eth.dll",
            "mk500_ac97.dll", "mk500_keys.dll", "mk500_wave.dll",
            "pword.exe", "iesample.exe", "softkb.dll", "wceload.exe", "sdbus.dll", "sdmemory.dll"}
if not required <= {name.lower() for name in rom["module_names"]}:
    raise SystemExit("A required CE6 desktop/test component is missing")
if rom["cpu_type"] != "0x000001C2" or rom["ram_end_va_exclusive"] != "0x90000000":
    raise SystemExit("Wrong CPU or RAM size")
digest = hashlib.sha256(raw).digest()
header = ("/* Generated from the hardware NK.BIN, never from the CERF LCD fixture. */\n"
          "#ifndef MK500_EXPECTED_IMAGE_H\n#define MK500_EXPECTED_IMAGE_H\n"
          f"#define MK500_EXPECTED_BIN_BYTES {len(raw)}u\n"
          "static const unsigned char mk500ExpectedSha256[32] = {" +
          ",".join(f"0x{x:02x}" for x in digest) + "};\n#endif\n")
(root/"loader/out/expected_image.h").write_text(header, encoding="ascii")
(root/"reports/ce6-mk500-image.json").write_text(json.dumps({
    "file": str(source), "bytes": len(raw), "sha256": digest.hex(),
    "entry_pa": "0xA0101000", "image": {k:v for k,v in info.items() if k != "records"},
    "rom": rom, "gwes_runtime_validated": False, "physical_device_boot_validated": False
}, indent=2), encoding="utf-8")
print(f"Pinned NK.BIN: {len(raw)} bytes / SHA256 {digest.hex()}")
