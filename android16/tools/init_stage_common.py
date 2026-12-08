"""Shared A4 artifact inspection; reading a CPIO never executes Android code."""
import gzip
import hashlib
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
OUTPUT = PROJECT / "build/init-a4"


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def cpio_files(path):
    data = path.read_bytes()
    if data[:2] == b"\x1f\x8b":
        data = gzip.decompress(data)
    offset, files = 0, {}
    while offset + 110 <= len(data):
        header = data[offset:offset + 110]
        if header[:6] not in (b"070701", b"070702"):
            raise RuntimeError(f"Invalid CPIO header at {offset}: {path}")
        fields = [int(header[6 + i * 8:14 + i * 8], 16) for i in range(13)]
        size, namesize = fields[6], fields[11]
        name = data[offset + 110:offset + 110 + namesize - 1].decode("ascii")
        start = (offset + 110 + namesize + 3) & ~3
        end = start + size
        if namesize < 1 or end > len(data):
            raise RuntimeError("Truncated CPIO archive")
        if name == "TRAILER!!!":
            return files
        if size:
            files[name.lstrip("/").removeprefix("./")] = data[start:end]
        offset = (end + 3) & ~3
    raise RuntimeError("Missing CPIO trailer")


def inspect_initramfs(path):
    files = cpio_files(path)
    expected = {"init": OUTPUT / "mk500-stage0", "sbin/mk500-stage0": OUTPUT / "mk500-stage0",
                "sbin/android-init": OUTPUT / "android-init", "init.rc": PROJECT / "stage1/init.rc",
                "init.mk500.rc": PROJECT / "stage1/init.mk500.rc", "default.prop": PROJECT / "stage1/default.prop"}
    result = {}
    for name, source in expected.items():
        if files.get(name) != source.read_bytes():
            raise RuntimeError(f"The kernel initramfs embeds a different {name}")
        result[name] = hashlib.sha256(files[name]).hexdigest()
    if set(files) != set(expected):
        raise RuntimeError(f"Unexpected initramfs payload: {sorted(set(files) - set(expected))}")
    return result
