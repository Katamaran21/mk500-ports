"""Assemble the MK500 A5.3 SD kit offline from a local Donut SDK archive."""

import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile
from zipfile import ZipFile

from prepare_android_images import cpio_entries, create_ext2, unpack_system

SDK_PREFIX = "android-1.6_r03-linux/images/"
SDK_SHA256 = "a8c4e3b32269c6b04c2adeabd112fce42f292dab1a40ef3b08ea7d4212be0df4"
INIT_SHA256 = "8e3c51399e5a2888d9c395b3293ea18ecf699ae4af7fdeba41f8c9a20e56c1c2"
KERNEL_SHA256 = "5718e54b3ffd1193c793e0664c3ecce21435c2617821c1b4eb382f12146c49d8"
CONTROLS_SHA256 = "4662fb76de27606dd7c5ff75794fef3a2a8f4d6b748013eedb0b0c5cdd2b00ee"
SEED_SHA256 = "c7187345034edfa15b4cb7cefbf7763befaef3b0688bd0b89c77274a82d1d9a9"
KIT = "ANDROID16_GUI_RUN"
LAUNCHERS = {
    "ANDROID.EXE": "a0148b943352a64fb4766b69df9908523ec65ebc278e7f00ddd0288274a00369",
    "ANDCHECK.EXE": "04f0dfe4f0de8cf4283caf2c474c121a86a117fc6a1b14fd608fc9b567c2ae7e",
}


def require_digest(path, expected):
    with path.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != expected:
            raise ValueError(f"SHA-256 mismatch: {path}")


def splice(bundle, section, payload):
    return bundle.read(section + ".head") + payload + bundle.read(section + ".tail")


def pack_gzip(bundle, section, payload):
    compressed = subprocess.run(["gzip", "-n", "-9", "-c"], input=payload,
                                capture_output=True, check=True).stdout
    return bundle.read(section + ".gzip-header") + compressed[10:]


def restore_kernel(bundle, ramdisk, target):
    init_files = [payload for name, _, payload in cpio_entries(ramdisk) if name.lstrip("/") == "init"]
    if len(init_files) != 1 or hashlib.sha256(init_files[0]).hexdigest() != INIT_SHA256:
        raise ValueError("The SDK ramdisk does not contain the matching Android init")
    ramfs = pack_gzip(bundle, "ramfs", splice(bundle, "ramfs", init_files[0]))
    image = pack_gzip(bundle, "linux", splice(bundle, "linux", ramfs))
    target.write_bytes(splice(bundle, "kernel", image))
    try:
        require_digest(target, KERNEL_SHA256)
    except ValueError as error:
        raise ValueError("Could not reconstruct the exact A5.3 kernel (tested with GNU gzip 1.14)") from error


def prepare_system(sdk_system, controls, scratch, destination):
    root = scratch / "system-root"
    metadata, _, _ = unpack_system(sdk_system, root)
    build_prop = root / "build.prop"
    props = dict(line.split("=", 1) for line in build_prop.read_text().splitlines()
                 if "=" in line and not line.startswith("#"))
    if (props.get("ro.build.version.release"), props.get("ro.build.version.sdk")) != ("1.6", "4"):
        raise ValueError("The SDK system image must be Android 1.6 / API 4")
    props.update({"ro.product.model": "Symbol MK500", "ro.product.device": "mk500",
                  "ro.product.board": "pxa270", "ro.product.brand": "Symbol",
                  "ro.sf.lcd_density": "120", "dalvik.vm.heapsize": "16m",
                  "ro.kernel.android.checkjni": "0", "ro.config.nocheckin": "yes"})
    build_prop.write_text("".join(f"{key}={value}\n" for key, value in props.items()))
    metadata["/build.prop"].update(uid=0, gid=0, mode=0o100644)
    for package in ("Phone", "Mms", "OpenWnn", "PinyinIME"):
        removed = f"app/{package}.apk"
        (root / removed).unlink()
        del metadata["/" + removed]
    require_digest(controls, CONTROLS_SHA256)
    shutil.copyfile(controls, root / "app/MK500Controls.apk")
    metadata["/app/MK500Controls.apk"] = {"uid": 0, "gid": 0, "mode": 0o100644}
    create_ext2(destination, 96 * 1024 * 1024, root, metadata, "MK500_SYSTEM", stage=scratch)


def copy_member(archive, member, target):
    with archive.open(member) as source, target.open("xb") as output:
        shutil.copyfileobj(source, output)


def assemble(sdk_path, bundle_path, target, calibration=None):
    if target.exists() or target.is_symlink():
        raise ValueError(f"Refusing to overwrite {target}")
    require_digest(sdk_path, SDK_SHA256)
    with tempfile.TemporaryDirectory(prefix="mk500-a53-") as working:
        scratch = Path(working)
        staged = scratch / KIT
        staged.mkdir()
        ramdisk = scratch / "ramdisk.img"
        sdk_system = scratch / "system.img"
        controls = scratch / "MK500Controls.apk"
        data = staged / "data.ext2"
        with ZipFile(sdk_path) as sdk, ZipFile(bundle_path) as bundle:
            copy_member(sdk, SDK_PREFIX + "ramdisk.img", ramdisk)
            copy_member(sdk, SDK_PREFIX + "system.img", sdk_system)
            restore_kernel(bundle, ramdisk, staged / "kernel.zImage")
            copy_member(bundle, controls.name, controls)
            copy_member(bundle, data.name, data)
            require_digest(data, SEED_SHA256)
            subprocess.run(["e2fsck", "-fn", data], capture_output=True, check=True)
            for name, digest in LAUNCHERS.items():
                copy_member(bundle, name, staged / name)
                require_digest(staged / name, digest)
        system = scratch / "system.ext2"
        prepare_system(sdk_system, controls, scratch, system)
        system.rename(staged / system.name)
        if calibration is not None:
            shutil.copyfile(calibration, staged / "touch-calibration.txt")
        target.mkdir()
        for source in staged.iterdir():
            shutil.copyfile(source, target / source.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True, help="local android-1.6_r03-linux.zip")
    parser.add_argument("--bundle", type=Path, default=Path(__file__).with_name("a53-inputs.zip"))
    parser.add_argument("--output", type=Path, default=Path.cwd(), help="existing parent directory")
    parser.add_argument("--calibration", type=Path, help="your MK500 touch-calibration.txt")
    options = parser.parse_args()
    for tool in ("gzip", "mke2fs", "debugfs", "e2fsck"):
        if shutil.which(tool) is None:
            parser.error(f"Missing {tool}; run under Linux or WSL with gzip and e2fsprogs")
    if not options.output.is_dir():
        parser.error("The output parent must already exist")
    target = options.output / KIT
    try:
        assemble(options.sdk, options.bundle, target, options.calibration)
    except subprocess.CalledProcessError as error:
        message = (error.stderr or error.stdout or b"").decode(errors="replace").strip()
        parser.error(message or str(error))
    except (OSError, ValueError, KeyError, RuntimeError) as error:
        parser.error(str(error))
    print(f"Assembled {target.resolve()}")


if __name__ == "__main__":
    main()
