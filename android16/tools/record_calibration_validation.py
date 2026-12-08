#!/usr/bin/env python3
"""Bind the ARM calibration test to the initramfs in this kernel build."""
import argparse
from datetime import datetime, timezone
import gzip
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EXPECTED_OUTPUT = "ARMv5 calibration state-machine self-test passed (15 cases)\n"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def initramfs_init(path):
    data = path.read_bytes()
    if data[:2] == b"\x1f\x8b":
        data = gzip.decompress(data)
    offset = 0
    while offset + 110 <= len(data):
        header = data[offset:offset + 110]
        if header[:6] not in (b"070701", b"070702"):
            raise RuntimeError("Invalid initramfs CPIO header")
        fields = [int(header[6 + i * 8:14 + i * 8], 16) for i in range(13)]
        size, name_size = fields[6], fields[11]
        name_start = offset + 110
        name = data[name_start:name_start + name_size - 1]
        payload_start = (name_start + name_size + 3) & ~3
        payload_end = payload_start + size
        if payload_end > len(data):
            raise RuntimeError("Truncated initramfs CPIO payload")
        if name in (b"init", b"/init", b"./init"):
            return data[payload_start:payload_end]
        if name == b"TRAILER!!!":
            break
        offset = (payload_end + 3) & ~3
    raise RuntimeError("The kernel initramfs has no /init")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--kernel-dir", type=Path, required=True)
    args = parser.parse_args()
    binding = json.loads((ROOT / "build/kernel-binding.json").read_text())
    if digest(ROOT / "build/kernel.zImage") != binding["sha256"]:
        raise RuntimeError("Kernel binding is stale")
    if 'CONFIG_LOCALVERSION="-mk500-sd-a3"' not in (ROOT / "build/kernel.config").read_text():
        raise RuntimeError("This calibration validation requires revision A3")
    test_log = ROOT / "build/init-selftest.log"
    if test_log.read_text() != EXPECTED_OUTPUT:
        raise RuntimeError("The 15 ARMv5 calibration scenarios did not pass")
    init = ROOT / "build/linux-test-init"
    if digest(init) != digest(args.build_dir / "init"):
        raise RuntimeError("The packaged init differs from the tested ARM executable")
    cpio = args.kernel_dir / "usr/initramfs_data.cpio.gz"
    if not cpio.is_file():
        cpio = args.kernel_dir / "usr/initramfs_data.cpio"
    if initramfs_init(cpio) != init.read_bytes():
        raise RuntimeError("The kernel embeds a different /init")
    sources = []
    for name in ("init.c", "calibration.c", "calibration.h", "test_calibration.c", "start.S"):
        source = ROOT / "bringup" / name
        if digest(source) != digest(args.build_dir / name):
            raise RuntimeError(f"Calibration source changed during the build: {name}")
        sources.append({"file": source.relative_to(ROOT).as_posix(), "sha256": digest(source)})
    font = ROOT / "build/font8x8.h"
    if digest(font) != digest(args.build_dir / font.name):
        raise RuntimeError("The build uses a different font header")
    sources.append({"file": font.relative_to(ROOT).as_posix(), "sha256": digest(font)})
    for source in sorted((ROOT / "bringup/include").rglob("*")):
        if source.is_file():
            copied = args.build_dir / "include" / source.relative_to(ROOT / "bringup/include")
            if digest(source) != digest(copied):
                raise RuntimeError(f"The build uses a different compatibility header: {source}")
            sources.append({"file": source.relative_to(ROOT).as_posix(), "sha256": digest(source)})
    report = {
        "passed": True, "revision": "A3", "cases": 15,
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "execution": "qemu-arm -cpu arm926: ARMv5 userspace, not a board emulation",
        "scope": "contact settling, release debounce, stationary input, affine calibration and rejection",
        "hardware_touch_calibration_validated": False,
        "kernel_sha256": binding["sha256"],
        "kernel_config_sha256": digest(ROOT / "build/kernel.config"),
        "system_map_sha256": digest(ROOT / "build/System.map"),
        "init_sha256": digest(init), "kernel_embedded_init_matches": True,
        "test_log_sha256": digest(test_log), "sources": sources,
    }
    (ROOT / "build/calibration-validation.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({key: value for key, value in report.items() if key != "sources"}, indent=2))


if __name__ == "__main__":
    main()
