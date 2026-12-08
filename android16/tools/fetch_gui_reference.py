#!/usr/bin/env python3
"""Pin the Donut source references used for the SDK GUI ABI and touch mapping."""
import base64
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
DEST = ROOT / "sources/donut-gui-reference"
TAG = "android-1.6_r2"
FILES = {
    "EGLDisplaySurface.cpp": ("frameworks/base", "libs/ui/EGLDisplaySurface.cpp"),
    "EGLDisplaySurface.h": ("frameworks/base", "include/ui/EGLDisplaySurface.h"),
    "DisplayHardware.cpp": ("frameworks/base", "libs/surfaceflinger/DisplayHardware/DisplayHardware.cpp"),
    "DisplayHardwareBase.cpp": ("frameworks/base", "libs/surfaceflinger/DisplayHardware/DisplayHardwareBase.cpp"),
    "SurfaceFlinger.cpp": ("frameworks/base", "libs/surfaceflinger/SurfaceFlinger.cpp"),
    "system_init.cpp": ("frameworks/base", "cmds/system_server/library/system_init.cpp"),
    "EventHub.cpp": ("frameworks/base", "libs/ui/EventHub.cpp"),
    "KeyInputQueue.java": ("frameworks/base", "services/java/com/android/server/KeyInputQueue.java"),
    "InputDevice.java": ("frameworks/base", "services/java/com/android/server/InputDevice.java"),
    "WindowManagerService.java": ("frameworks/base", "services/java/com/android/server/WindowManagerService.java"),
    "AlarmManagerService.cpp": ("frameworks/base", "services/jni/com_android_server_AlarmManagerService.cpp"),
    "power.c": ("hardware/libhardware_legacy", "power/power.c"),
    "power_qemu.c": ("hardware/libhardware_legacy", "power/power_qemu.c"),
    "android_natives.h": ("frameworks/base", "include/ui/egl/android_natives.h"),
}


def fetch(item):
    name, (repo, source) = item
    url = f"https://android.googlesource.com/platform/{repo}/+/{TAG}/{source}?format=TEXT"
    cached = DEST / name
    if cached.is_file():
        data = cached.read_bytes()
        return {"file": name, "source": url, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(), "cached": True}
    try:
        data = base64.b64decode(urllib.request.urlopen(url, timeout=20).read())
    except urllib.error.HTTPError as error:
        mirror = "https://raw.githubusercontent.com/aosp-mirror/platform_" + repo.replace("/", "_") + "/" + TAG + "/" + source
        try:
            data = urllib.request.urlopen(mirror, timeout=20).read()
            url = mirror
        except urllib.error.HTTPError as mirror_error:
            if error.code == 404 and mirror_error.code == 404:
                return {"file": name, "source": url, "missing": True}
            raise
    (DEST / name).write_bytes(data)
    return {"file": name, "source": url, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def main():
    DEST.mkdir(exist_ok=True)
    with ThreadPoolExecutor(max_workers=2) as pool:
        records = list(pool.map(fetch, FILES.items()))
    report = {"tag": TAG, "usage": "Source reference for supplied SDK ARMv5 userspace; not a complete AOSP rebuild", "files": records}
    (DEST / "source-lock.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({"tag": TAG, "downloaded": sum(not item.get("missing") for item in records),
                      "missing": [item["file"] for item in records if item.get("missing")], "directory": str(DEST)}))


if __name__ == "__main__":
    main()
