#!/usr/bin/env python3
"""Build an API 4 navigation overlay with the supplied Android 1.6 SDK."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import urllib.request

PROJECT = Path(__file__).resolve().parents[1]
WORK = Path("/home/unix/mk500-android16")
BUILD = WORK / "stage2/navigation"
SDK = WORK / "sdk/android-1.6_r03-linux"
OUTPUT = PROJECT / "build/gui-a5"
SOURCE = PROJECT / "stage2/navigation"


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def run(args, log):
    with (OUTPUT / log).open("w") as target:
        result = subprocess.run([str(a) for a in args], stdout=target, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f"Navigation build failed: {log}\n{(OUTPUT / log).read_text()[-5000:]}")


def legacy_signature(apk, key):
    """Donut verifies the SF bytes directly, without modern CMS signedAttrs."""
    import zipfile
    pkcs12 = BUILD / "mk500-dev.p12"
    private = BUILD / "mk500-dev-private.pem"
    certificate = BUILD / "mk500-dev-public.pem"
    signature_file = BUILD / "legacy-signature.sf"
    signature_block = BUILD / "legacy-signature.der"
    old_mask = os.umask(0o077)
    try:
        run(["keytool", "-importkeystore", "-srckeystore", key, "-srcstoretype", "JKS",
             "-srcstorepass", "android", "-srcalias", "mk500", "-destkeystore", pkcs12,
             "-deststoretype", "PKCS12", "-deststorepass", "android", "-destkeypass", "android",
             "-noprompt"], "navigation-key-export.log")
        pkcs12.chmod(0o600)
        run(["openssl", "pkcs12", "-in", pkcs12, "-passin", "pass:android", "-nocerts", "-nodes",
             "-out", private], "navigation-private-export.log")
        private.chmod(0o600)
        run(["keytool", "-exportcert", "-rfc", "-keystore", key, "-storepass", "android",
             "-alias", "mk500", "-file", certificate], "navigation-certificate-export.log")
        with zipfile.ZipFile(apk) as archive:
            signature_file.write_bytes(archive.read("META-INF/MK500.SF"))
        run(["openssl", "cms", "-sign", "-binary", "-noattr", "-md", "sha1",
             "-signer", certificate, "-inkey", private, "-in", signature_file,
             "-outform", "DER", "-out", signature_block], "navigation-legacy-sign.log")
    finally:
        if private.exists():
            private.unlink()
        if pkcs12.exists():
            pkcs12.unlink()
        os.umask(old_mask)
    verified = BUILD / "legacy-signature-verified.sf"
    run(["openssl", "cms", "-verify", "-binary", "-noverify", "-inform", "DER",
         "-in", signature_block, "-content", signature_file, "-out", verified], "navigation-legacy-verify.log")
    if verified.read_bytes() != signature_file.read_bytes():
        raise RuntimeError("Legacy APK signature verification changed the SF bytes")
    run(["openssl", "cms", "-cmsout", "-print", "-inform", "DER", "-in", signature_block],
        "navigation-legacy-signature-format.log")
    if "signedAttrs:\n          <ABSENT>" not in (OUTPUT / "navigation-legacy-signature-format.log").read_text():
        raise RuntimeError("Legacy Android APK signature unexpectedly contains signed attributes")
    replacement = BUILD / "navigation-legacy.apk"
    with zipfile.ZipFile(apk) as source, zipfile.ZipFile(replacement, "w", compression=zipfile.ZIP_DEFLATED) as target:
        for entry in source.infolist():
            target.writestr(entry, signature_block.read_bytes() if entry.filename == "META-INF/MK500.RSA" else source.read(entry))
    shutil.copyfile(replacement, apk)


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    compiler = PROJECT / "sources/ecj-4.6.1.jar"
    url = "https://repo.maven.apache.org/maven2/org/eclipse/jdt/core/compiler/ecj/4.6.1/ecj-4.6.1.jar"
    if not compiler.exists():
        data = urllib.request.urlopen(url, timeout=30).read()
        expected = urllib.request.urlopen(url + ".sha1", timeout=30).read().decode().strip()
        if hashlib.sha1(data).hexdigest() != expected:
            raise RuntimeError("ECJ artifact differs from the Maven checksum")
        compiler.write_bytes(data)
    classes = BUILD / "classes"
    classes.mkdir(exist_ok=True)
    sources = sorted((SOURCE / "src").rglob("*.java"))
    run(["java", "-jar", compiler, "-source", "1.5", "-target", "1.5", "-bootclasspath", SDK / "android.jar",
         "-d", classes, *sources], "navigation-java-build.log")
    dex = BUILD / "classes.dex"
    run(["java", "-jar", SDK / "tools/lib/dx.jar", "--dex", f"--output={dex}", classes], "navigation-dex-build.log")
    aapt = SDK / "tools/aapt"
    aapt.chmod(0o755)
    unsigned = BUILD / "navigation-unsigned.apk"
    (BUILD / "apk-content").mkdir(exist_ok=True)
    run([aapt, "package", "-f", "-M", SOURCE / "AndroidManifest.xml", "-I", SDK / "android.jar",
         "-F", unsigned, BUILD / "apk-content"], "navigation-aapt-build.log")
    import zipfile
    with zipfile.ZipFile(unsigned, "a", compression=zipfile.ZIP_DEFLATED) as archive:
        archive.write(dex, "classes.dex")
    key = BUILD / "mk500-dev.keystore"
    if not key.exists():
        run(["keytool", "-genkeypair", "-keystore", key, "-storetype", "JKS", "-storepass", "android",
             "-keypass", "android", "-alias", "mk500", "-keyalg", "RSA", "-keysize", "2048",
             "-sigalg", "SHA1withRSA", "-validity", "10000", "-dname", "CN=MK500 Development"], "navigation-dev-key.log")
    apk = OUTPUT / "MK500Controls.apk"
    shutil.copyfile(unsigned, apk)
    run(["jarsigner", "-keystore", key, "-storepass", "android", "-keypass", "android",
         "-sigalg", "SHA1withRSA", "-digestalg", "SHA1", apk, "mk500"], "navigation-apk-sign.log")
    legacy_signature(apk, key)
    run([aapt, "dump", "badging", apk], "navigation-apk-badging.log")
    report = {"android_api": 4, "apk_sha256": digest(apk), "apk_bytes": apk.stat().st_size,
              "android_sdk_jar_sha256": digest(SDK / "android.jar"), "ECJ_source": url,
              "ECJ_sha256": digest(compiler), "Java_target": "1.5", "dex_magic": dex.read_bytes()[:8].decode("ascii"),
              "signing": "Local development JKS; APK v1 SHA1/RSA detached PKCS7 without signedAttrs for Donut; private key stays in WSL",
              "legacy_signature_cryptographically_verified": True,
              "sources": [{"file": str(p.relative_to(PROJECT)), "sha256": digest(p)} for p in sources + [SOURCE / "AndroidManifest.xml"]]}
    (OUTPUT / "navigation-build.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report), flush=True)


if __name__ == "__main__":
    main()
