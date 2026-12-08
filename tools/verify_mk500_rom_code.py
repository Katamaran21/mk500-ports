"""Confirm tested ARM function bytes are present in the final CE6 ROM.

Only PE relocation words are excluded: makeimg changes their address literals.
Every other byte, including branches and MMIO constants, must be identical.
"""
import hashlib
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from inspect_images import inspect_bin, inspect_flash
from test_mk500_cache_irq import ArmImage, RELEASE

raw = (RELEASE / "nk.bin").read_bytes()
info = inspect_bin(raw)
base = int(info["image_start"], 16)
flat = bytearray(info["image_length"])
for record in info["records"]:
    offset = int(record["file_offset"], 16)
    destination = int(record["address"], 16) - base
    flat[destination:destination + record["length"]] = raw[offset:offset + record["length"]]
rom = inspect_flash(flat, base)["rom_images"][0]
header = int(rom["romhdr_file_offset"], 16)
modules = {}
for index in range(rom["module_count"]):
    toc = struct.unpack_from("<8I", flat, header + 84 + index * 32)
    name_offset = toc[4] - base
    name = bytes(flat[name_offset:flat.index(0, name_offset)]).decode("ascii").lower()
    objects, flags, entry, image_base = struct.unpack_from("<HHII", flat, toc[5] - base)
    modules[name] = [struct.unpack_from("<6I", flat, toc[6] - base + section * 24) for section in range(objects)]

targets = {
    "oal": ("nk.exe", ("XScaleFlushDCache", "BSPIntrDisableIrq", "BSPIntrActiveIrq")),
    "touch": ("touch.dll", ("DdsiTouchPanelGetPoint", "Convert")),
    "mk500_keys": ("mk500_keys.dll", ("MK500KeysStep", "KYS_Init")),
    "mk500_ac97": ("mk500_ac97.dll", ("MK500CodecRead", "MK500CodecWrite", "MK500CodecUpdate", "ReadRaw", "WriteRaw")),
    "mk500_wave": ("mk500_wave.dll", ("PDD_WaveProc", "PDD_AudioGetInterruptType", "StartDMA", "ConfigurePlayback",
                                      "MK500AudioFormat", "MK500PcmConvert", "MK500AudioFill", "MK500AudioComplete")),
}
theme_components = {}
for pe_name, objects in {
    "gwes": ("gwes_lib:nclientviewxp.obj", "gwes_lib:buttonviewxp.obj",
             "gwes_lib:gcacheviewxp.obj", "gwes_lib:sbcmnviewxp.obj", "gwes_lib:statctlviewxp.obj"),
    "commctrl": ("commctrlviewxp:commctrlviewxp.obj", "commctrlviewxp:toolbarviewxp.obj",
                 "commctrlviewxp:headerviewxp.obj", "commctrlviewxp:progressviewxp.obj",
                 "commctrlviewxp:rebarviewxp.obj", "commctrlviewxp:trackbarviewxp.obj"),
}.items():
    entries = re.findall(r"\b\d+:\w+\s+(\S+)\s+([0-9a-fA-F]{8})\s+f\s+(\S+)",
                         (RELEASE / (pe_name + ".map")).read_text(errors="replace"))
    selected = []
    for component in objects:
        matches = [entry for entry in entries if entry[2] == component]
        assert matches, "Missing native XP drawing component: " + component
        selected.append(matches[0][0])
    targets[pe_name] = (pe_name + ".dll", tuple(selected))
    theme_components[pe_name] = dict(zip(objects, selected))
explorer_map = (RELEASE / "explorer.map").read_text(errors="replace")
luna_functions = []
for name in ("MK500LunaDrawBar", "MK500LunaDrawButton", "MK500LunaStartFont"):
    matches = re.findall(r"\b\d+:\w+\s+(\?" + name + r"@@\S+)\s+[0-9a-fA-F]{8}\s+f\s+taskbar:luna.obj", explorer_map)
    assert len(set(matches)) == 1, "Missing or ambiguous Luna shell function: " + name
    luna_functions.append(matches[0])
targets["explorer"] = ("explorer.exe", tuple(luna_functions))
pe_inputs, map_inputs = {}, {}
checks = []
for pe_name, (rom_name, functions) in targets.items():
    image = ArmImage(RELEASE, pe_name, ".exe" if pe_name == "explorer" else None)
    pe_inputs[image.path.name] = hashlib.sha256(image.path.read_bytes()).hexdigest()
    map_inputs[pe_name + ".map"] = hashlib.sha256((RELEASE / (pe_name + ".map")).read_bytes()).hexdigest()
    mapped = image.pe.get_memory_mapped_image()
    function_addresses = sorted({int(match[1], 16) for match in re.finditer(
        r"\b\d+:\w+\s+\S+\s+([0-9a-fA-F]{8})\s+f\b", (RELEASE / (pe_name + ".map")).read_text(errors="replace"))})
    relocations = set()
    for block in getattr(image.pe, "DIRECTORY_ENTRY_BASERELOC", []):
        for relocation in block.entries:
            if relocation.type == 3:  # IMAGE_REL_BASED_HIGHLOW: address literal, not an ARM instruction.
                relocations.update(range(relocation.rva, relocation.rva + 4))
            elif relocation.type != 0:
                raise AssertionError(f"Unsupported relocation type {relocation.type} in {pe_name}")
    for function in functions:
        start = image.symbols[function]
        end = next(address for address in function_addresses if address > start)
        rva, length = start - image.base, end - start
        section = next(section for section in modules[rom_name] if section[1] <= rva < section[1] + section[0])
        virtual_size, section_rva, physical_size, data_address, real_address, flags = section
        within = rva - section_rva
        assert within + length <= physical_size, f"ROM code compressed or truncated: {rom_name}!{function}"
        actual = bytes(flat[data_address - base + within:data_address - base + within + length])
        expected = mapped[rva:rva + length]
        excluded = [index for index in range(length) if rva + index in relocations]
        mismatches = [index for index in range(length) if actual[index] != expected[index] and rva + index not in relocations]
        assert not mismatches, f"ROM differs from tested PE: {rom_name}!{function}, first offset {mismatches[:1]}"
        checks.append({"module": rom_name, "function": function, "bytes": length,
                       "rom_address": hex(real_address + within), "relocated_address_bytes_excluded": len(excluded),
                       "instruction_bytes_identical": True})
report = {"passed": True, "scope": __doc__, "image_sha256": hashlib.sha256(raw).hexdigest(),
          "test_source_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
          "pe_inputs": pe_inputs, "map_inputs": map_inputs, "theme_components": theme_components,
          "physical_boot_validated": False, "checks": checks}
destination = ROOT / "reports/mk500-b4-rom-code-validation.json"
destination.write_text(json.dumps(report, indent=2), encoding="utf-8")
print(json.dumps({"result": "PASS", "functions": len(checks), "report": str(destination.relative_to(ROOT))}))
