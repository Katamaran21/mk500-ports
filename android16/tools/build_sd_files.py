#!/usr/bin/env python3
"""Build a small, read-only SD browser with the installed Android 1.6 SDK."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import zipfile

import build_navigation as signing

PROJECT = Path(__file__).resolve().parents[1]
WORK = Path("/home/unix/mk500-android16")
BUILD = WORK / "stage2/offline-installs/doodlejump-a53/files-build"
SDK = WORK / "sdk/android-1.6_r03-linux"
OUTPUT = PROJECT.parent / "reports/mk500-files"
SOURCE = PROJECT / "stage2/files"


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def run(args, name):
    log = OUTPUT / name
    with log.open("w") as out:
        result = subprocess.run([str(arg) for arg in args], stdout=out, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f"Build failed: {log}\n{log.read_text()[-4000:]}")


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    classes = BUILD / "classes"
    classes.mkdir(exist_ok=True)
    compiler = PROJECT / "sources/ecj-4.6.1.jar"
    key = WORK / "stage2/navigation/mk500-dev.keystore"
    for required in (compiler, key, SDK / "android.jar"):
        if not required.is_file():
            raise RuntimeError(f"Existing toolchain file unavailable: {required}")
    sources = sorted((SOURCE / "src").rglob("*.java"))
    run(["java", "-jar", compiler, "-source", "1.5", "-target", "1.5", "-bootclasspath",
         SDK / "android.jar", "-d", classes, *sources], "files-java-build.log")
    dex = BUILD / "classes.dex"
    run(["java", "-jar", SDK / "tools/lib/dx.jar", "--dex", f"--output={dex}", classes],
        "files-dex-build.log")
    content = BUILD / "apk-content"
    content.mkdir(exist_ok=True)
    unsigned = BUILD / "files-unsigned.apk"
    aapt = SDK / "tools/aapt"
    run([aapt, "package", "-f", "-M", SOURCE / "AndroidManifest.xml", "-I", SDK / "android.jar",
         "-F", unsigned, content], "files-aapt-build.log")
    with zipfile.ZipFile(unsigned, "a", compression=zipfile.ZIP_DEFLATED) as archive:
        archive.write(dex, "classes.dex")
    apk = OUTPUT / "MK500Files.apk"
    shutil.copyfile(unsigned, apk)
    run(["jarsigner", "-keystore", key, "-storepass", "android", "-keypass", "android",
         "-sigalg", "SHA1withRSA", "-digestalg", "SHA1", apk, "mk500"], "files-apk-sign.log")
    # Keep the navigation build and its recorded evidence untouched.
    signing.BUILD = BUILD
    signing.OUTPUT = OUTPUT
    signing.legacy_signature(apk, key)
    run([aapt, "dump", "badging", apk], "files-apk-badging.log")
    report = {
        "package": "org.mk500.files", "launch_activity": "org.mk500.files.FilesActivity",
        "android_api": 4, "apk_bytes": apk.stat().st_size, "apk_sha256": digest(apk),
        "dex_magic": dex.read_bytes()[:8].decode("ascii"),
        "legacy_signature_cryptographically_verified": True,
        "features": ["browse SD folders", "open APK in PackageInstaller", "bounded UTF-8 text viewer"],
        "background_service": False, "filesystem_writes": False,
        "sources": [{"file": str(path.relative_to(PROJECT)), "sha256": digest(path)}
                    for path in sources + [SOURCE / "AndroidManifest.xml"]],
        "real_device_launch_verified": False,
    }
    (OUTPUT / "files-build.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report), flush=True)


if __name__ == "__main__":
    main()
