#!/usr/bin/env python3
"""Derive a separate Linux trampoline from the device-confirmed CE5 transition."""
from pathlib import Path
import re

project = Path(__file__).resolve().parents[1]
source = (project.parent / "loader/trampoline.s").read_text()
source = re.sub(r"\bMK500(?!Read)([A-Za-z0-9_]*)", r"MK500Linux\1", source)
source = source.replace("    EXPORT MK500LinuxPhysicalFailure", "    EXPORT MK500LinuxPhysicalFailure\n    EXPORT MK500LinuxPhysicalHalt")
source = source.replace("0xA000F000", "0xA3E00000").replace("0xA000F800", "0xA3E01000").replace("0xA0020000", "0xA3E10000")
source = source.replace("    ldr     sp, [r7, #28]", "    ; Linux ARM boot protocol: SVC, ARM, IRQ and FIQ masked.\n    mov     r1, #0xD3\n    msr     cpsr_c, r1\n    ldr     sp, [r7, #28]")
anchor = "    ; Compare the physical destination after copying, while all caches are off."
if anchor not in source:
    raise RuntimeError("CE5 trampoline copy anchor changed")
source = source.replace(anchor, '''    ; ATAG list is copied only after all source pages have been consumed.
    ldr     r8, [r7, #68]
    ldr     r9, [r7, #72]
    ldr     r1, [r7, #36]
    mov     r1, r1, lsr #2
MK500LinuxAtagWord
    ldr     r2, [r8], #4
    str     r2, [r9], #4
    subs    r1, r1, #1
    bne     MK500LinuxAtagWord
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4

''' + anchor)
source = source.replace("    mov     r1, #0\n    mov     r2, #0\n    mov     r3, #0\n    bx      r11", "    ldr     r1, [r7, #76] ; private MK500 Linux machine ID\n    ldr     r2, [r7, #72] ; physical ATAG list address\n    mov     r3, #0\n    bx      r11")
source = source.replace("CE6", "Linux")
# The Linux handoff has eight header words; the CE6 handoff had nine.
# Adjust the diagnostic LCD register loads together, avoiding replacement collisions.
prefix, failure = source.split("\nMK500LinuxPhysicalFailure\n", 1)
failure = re.sub(r"\[r2, #(36|40|44|48|52)\]", lambda m: f"[r2, #{int(m[1])-4}]", failure)
source = prefix + "\nMK500LinuxPhysicalFailure\n" + failure
for forbidden in ("0xA000F000", "0xA000F800", "0xA0020000"):
    if forbidden in source:
        raise RuntimeError("CE6 memory reservation leaked into the Linux trampoline")
target = project / "loader/trampoline.s"
target.write_text(source)
print(f"Generated {target}")
