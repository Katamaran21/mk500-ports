"""Artifact checks shared by A5 recording and packaging."""
import hashlib
from pathlib import Path
import struct
import zlib
from init_stage_common import cpio_files, digest

PROJECT = Path(__file__).resolve().parents[1]
OUTPUT = PROJECT / "build/gui-a5"
GUI_REVISION = "A5.3"


def inspect_gui_initramfs(path):
    files = cpio_files(path)
    expected = {"init": OUTPUT / "mk500-stage0", "sbin/mk500-stage0": OUTPUT / "mk500-stage0",
                "sbin/android-init": OUTPUT / "android-init", "init.rc": PROJECT / "stage2/init.rc",
                "init.mk500.rc": PROJECT / "stage2/init.mk500.rc", "default.prop": PROJECT / "stage2/default.prop"}
    if set(files) != set(expected):
        raise RuntimeError("Unexpected A5 initramfs payload")
    result = {}
    for name, source in expected.items():
        if files[name] != source.read_bytes():
            raise RuntimeError(f"A5 kernel embeds a stale {name}")
        result[name] = hashlib.sha256(files[name]).hexdigest()
    return result


def require_hashes(root, records):
    for record in records:
        path = root / record["file"]
        if not path.resolve().is_relative_to(root.resolve()) or digest(path) != record["sha256"]:
            raise RuntimeError(f"Recorded A5 file changed: {record['file']}")


def framebuffer_png(raw, target):
    if len(raw) != 320 * 240 * 2:
        raise RuntimeError("Incomplete 320x240 RGB565 framebuffer")
    rows = bytearray()
    for y in range(240):
        rows.append(0)
        for x in range(320):
            offset = (y * 320 + x) * 2
            color = raw[offset] | (raw[offset + 1] << 8)
            rows.extend((((color >> 11) & 31) * 255 // 31,
                         ((color >> 5) & 63) * 255 // 63, (color & 31) * 255 // 31))
    def chunk(kind, payload):
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))
    target.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 320, 240, 8, 2, 0, 0, 0)) +
                       chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
