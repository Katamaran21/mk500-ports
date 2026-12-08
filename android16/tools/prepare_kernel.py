#!/usr/bin/env python3
"""Apply the MK500 overlay to a pinned, ext4-hosted Linux 2.6.29 tree."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess

EXPECTED_COMMIT = "4bb8fa001050e579d1f0aedd2de8723a23426fe8"

def insert_once(path, marker, addition, anchor=None):
    text = path.read_text()
    if marker in text:
        return
    if anchor is None:
        text += "\n" + addition + "\n"
    else:
        if anchor not in text:
            raise RuntimeError(f"Missing patch anchor in {path}")
        text = text.replace(anchor, addition + "\n" + anchor, 1)
    path.write_text(text)

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--kernel", type=Path, required=True)
    p.add_argument("--project", type=Path, required=True)
    p.add_argument("--build-dir", type=Path)
    a = p.parse_args()
    kernel, project = a.kernel.resolve(), a.project.resolve()
    build = a.build_dir.resolve() if a.build_dir else project / "build"
    build.mkdir(parents=True, exist_ok=True)
    commit = subprocess.check_output(["git", "-C", str(kernel), "rev-parse", "HEAD"], text=True).strip()
    if commit != EXPECTED_COMMIT:
        raise RuntimeError(f"Kernel commit mismatch: {commit}")
    for source in (project / "kernel-overlay").rglob("*"):
        if source.is_file():
            target = kernel / source.relative_to(project / "kernel-overlay")
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
    shutil.copyfile(project / "shared/mk500_linux.h", kernel / "include/linux/mk500_linux.h")
    insert_once(kernel / "arch/arm/mach-pxa/Kconfig", "config MACH_SYMBOL_MK500", '''config MACH_SYMBOL_MK500
\tbool "Symbol MK500 launched from factory Windows CE5"
\tselect PXA27x
\thelp
\t  RAM kernel with removable SD storage. Internal Flash is not supported.
''', "config MACH_MAINSTONE")
    insert_once(kernel / "arch/arm/mach-pxa/Makefile", "CONFIG_MACH_SYMBOL_MK500", "obj-$(CONFIG_MACH_SYMBOL_MK500) += symbol-mk500.o")
    insert_once(kernel / "arch/arm/tools/mach-types", "MACH_SYMBOL_MK500", "symbol_mk500\t\tMACH_SYMBOL_MK500\tSYMBOL_MK500\t\t49005")
    insert_once(kernel / "drivers/video/Kconfig", "config FB_MK500", '''config FB_MK500
\tbool "MK500 inherited RGB565 framebuffer"
\tdepends on FB && MACH_SYMBOL_MK500
\tselect FB_CFB_FILLRECT
\tselect FB_CFB_COPYAREA
\tselect FB_CFB_IMAGEBLIT
''', "config FB_PXA")
    insert_once(kernel / "drivers/video/Makefile", "CONFIG_FB_MK500", "obj-$(CONFIG_FB_MK500) += mk500fb.o")
    insert_once(kernel / "drivers/input/touchscreen/Kconfig", "config TOUCHSCREEN_MK500", '''config TOUCHSCREEN_MK500
\tbool "MK500 WM9713 single-touch ADC"
\tdepends on MACH_SYMBOL_MK500
''', "config TOUCHSCREEN_ADS7846")
    insert_once(kernel / "drivers/input/touchscreen/Makefile", "CONFIG_TOUCHSCREEN_MK500", "obj-$(CONFIG_TOUCHSCREEN_MK500) += mk500ts.o")
    # Older host scripts expect COMMON symbols; modern GCC defaults to -fno-common.
    insert_once(kernel / "Makefile", "MK500_HOST_COMPAT", "# MK500_HOST_COMPAT\nHOSTCFLAGS += -fcommon", "KBUILD_CPPFLAGS :=")
    perl = kernel / "kernel/timeconst.pl"
    perl.write_text(perl.read_text().replace("defined(@val)", "@val"))
    # Export only the existing kernel font data for the GPL touch test.
    font = (kernel / "drivers/video/console/font_8x8.c").read_text(encoding="latin1")
    body = re.search(r"fontdata_8x8\[FONTDATAMAX\]\s*=\s*\{(.*?)\};", font, re.S).group(1)
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    values = re.findall(r"0x[0-9a-fA-F]{2}", body)
    if len(values) != 2048:
        raise RuntimeError("Unexpected Linux VGA font size")
    (build / "font8x8.h").write_text("/* Linux 2.6.29 VGA font; GPL-2.0. */\nstatic const unsigned char font8x8[2048] = {\n" +
        "\n".join(",".join(values[i:i+16]) + "," for i in range(0, 2048, 16)) + "\n};\n")
    shutil.copyfile(build / "font8x8.h", kernel / "arch/arm/mach-pxa/include/mach/mk500-font8x8.h")
    uncompress = kernel / "arch/arm/mach-pxa/include/mach/uncompress.h"
    if "mk500-uncompress.h" not in uncompress.read_text():
        uncompress.write_text('#ifdef CONFIG_MACH_SYMBOL_MK500\n#include <mach/mk500-uncompress.h>\n#else\n' +
                              uncompress.read_text() + '\n#endif\n')
    report = {"kernel_commit": commit, "source": "https://android.googlesource.com/kernel/goldfish", "branch": "android-goldfish-2.6.29",
              "machine_id": 49005, "internal_flash": "not registered; CONFIG_MTD must be disabled",
              "toolchain_sha256": hashlib.sha256((project / "sources/arm-eabi-4.4.0.tar.gz").read_bytes()).hexdigest()}
    (build / "source-lock.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report))

if __name__ == "__main__":
    main()
