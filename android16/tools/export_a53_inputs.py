"""Export redistributable A5.3 inputs, excluding all Android SDK payloads."""

import argparse
import gzip
import hashlib
from pathlib import Path
import stat
from zipfile import ZIP_DEFLATED, ZipFile

from assemble_a53_kit import (CONTROLS_SHA256, INIT_SHA256, KERNEL_SHA256,
                             LAUNCHERS, SEED_SHA256, require_digest)
from prepare_android_images import cpio_entries


def split_at(image, payload):
    if image.count(payload) != 1:
        raise ValueError("Expected exactly one copy of the input payload")
    offset = image.index(payload)
    return image[:offset], image[offset + len(payload):]


def export(kernel_tree, build, loaders, seed, output):
    kernel = kernel_tree / "arch/arm/boot/zImage"
    require_digest(kernel, KERNEL_SHA256)
    require_digest(seed, SEED_SHA256)
    controls = build / "MK500Controls.apk"
    require_digest(controls, CONTROLS_SHA256)
    for name, digest in LAUNCHERS.items():
        require_digest(loaders / name, digest)
    compressed_image = (kernel_tree / "arch/arm/boot/compressed/piggy.gz").read_bytes()
    initramfs = kernel_tree / "usr/initramfs_data.cpio.gz"
    compressed_ramfs = initramfs.read_bytes()
    if any(blob[:4] != bytes.fromhex("1f8b0800") for blob in (compressed_ramfs, compressed_image)):
        raise ValueError("Unexpected gzip header layout")
    entries = {name.lstrip("/"): content for name, mode, content in cpio_entries(initramfs)
               if stat.S_ISREG(mode)}
    stage0 = (build / "mk500-stage0").read_bytes()
    project = Path(__file__).resolve().parents[1] / "stage2"
    fixed = {"init": stage0, "sbin/mk500-stage0": stage0,
             **{name: (project / name).read_bytes() for name in ("init.rc", "init.mk500.rc", "default.prop")}}
    if set(entries) != set(fixed) | {"sbin/android-init"} or any(entries[name] != payload for name, payload in fixed.items()):
        raise ValueError("Unexpected compiled initramfs contents")
    sdk_init = entries["sbin/android-init"]
    if hashlib.sha256(sdk_init).hexdigest() != INIT_SHA256:
        raise ValueError("Unexpected stock Android init")
    pieces = {"kernel": split_at(kernel.read_bytes(), compressed_image),
              "linux": split_at(gzip.decompress(compressed_image), compressed_ramfs),
              "ramfs": split_at(gzip.decompress(compressed_ramfs), sdk_init)}
    with ZipFile(output, "x", compression=ZIP_DEFLATED, compresslevel=9) as package:
        for section, (head, tail) in pieces.items():
            if sdk_init in head or sdk_init in tail:
                raise ValueError("The template must not retain a copy of the SDK init")
            package.writestr(section + ".head", head)
            package.writestr(section + ".tail", tail)
        package.writestr("linux.gzip-header", compressed_image[:10])
        package.writestr("ramfs.gzip-header", compressed_ramfs[:10])
        package.write(controls, controls.name)
        package.write(seed, "data.ext2")
        for name in LAUNCHERS:
            package.write(loaders / name, name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("kernel-tree", "build", "loaders", "seed", "output"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    options = parser.parse_args()
    export(options.kernel_tree, options.build, options.loaders, options.seed, options.output)


if __name__ == "__main__":
    main()
