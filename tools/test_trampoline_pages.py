"""Run the compiled ARM page mover, LCD handoff and checksum in cacheless RAM.

The fixture comes from the C relocation planner using the full hardware image
and thousands of physical page swaps. This does not emulate CE5 LockPages,
the initial MMU switch or a complete MK500 boot.
"""
import hashlib
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools/.test-deps"))
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UcError
from unicorn.arm_const import UC_ARM_REG_R7, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_SP, UC_ARM_REG_PC, UC_ARM_REG_CPSR
import pefile

executable = ROOT / "loader/out/CEBOOT.EXE"
raw = executable.read_bytes()
pe = pefile.PE(data=raw)
mapping = (ROOT / "loader/out/CEBOOT.map").read_text(encoding="utf-8", errors="replace")
symbols = {match[1]: int(match[2], 16) for match in re.finditer(
    r'\b(MK500TrampolineBegin|MK500TrampolineEnd|MK500CopyMovesBegin|MK500PhysicalFailure)\s+([0-9a-fA-F]{8})\b', mapping)}
begin = symbols["MK500TrampolineBegin"]
code = pe.get_data(begin - pe.OPTIONAL_HEADER.ImageBase, symbols["MK500TrampolineEnd"] - begin)
fixture = (ROOT / "loader/out/host/page-move-fixture.bin").read_bytes()
magic, span, pages, moves, control, control_bytes, scratch = struct.unpack_from("<7I", fixture)
assert magic == 0x47504B4D and control_bytes == 0x20000
cursor = 28
physical = struct.unpack_from(f"<{pages}I", fixture, cursor)
cursor += pages * 4
move_table = fixture[cursor:cursor + moves * 12]
cursor += moves * 12
flat = fixture[cursor:]
assert len(flat) == pages * 4096 and span <= len(flat)
entry = 0xA0101000
checksum = sum(flat[:span]) & 0xFFFFFFFF
handoff = struct.pack("<20I", *[0x10203040 + i for i in range(20)])
results = []

for corrupt_checksum in (False, True):
    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    cpu.mem_map(0xA0000000, 0x4000000)
    for i, address in enumerate(physical):
        cpu.mem_write(address, flat[i * 4096:(i + 1) * 4096])
    cpu.mem_write(control + 0x4000, code)
    cpu.mem_write(control + 0x5200, move_table)
    cpu.mem_write(control + 0x5100, handoff)
    args = struct.pack("<17I", 0, 0xA0100000, span, entry, control, control,
                       control + 0x4000, control + control_bytes - 0x100,
                       control + 0x5100, 0, 0, 0,
                       checksum ^ int(corrupt_checksum), control, control + 0x5000,
                       control + 0x5200, moves)
    cpu.mem_write(control + 0x5000, args)
    cpu.reg_write(UC_ARM_REG_CPSR, 0xD3)
    cpu.reg_write(UC_ARM_REG_R7, control + 0x5000)
    cpu.reg_write(UC_ARM_REG_R10, span)
    cpu.reg_write(UC_ARM_REG_R11, entry)
    cpu.reg_write(UC_ARM_REG_SP, control + control_bytes - 0x100)
    start = control + 0x4000 + symbols["MK500CopyMovesBegin"] - begin
    failure = control + 0x4000 + symbols["MK500PhysicalFailure"] - begin
    stop = failure if corrupt_checksum else entry
    try:
        cpu.emu_start(start, stop, timeout=60_000_000, count=200_000_000)
    except UcError as error:
        raise RuntimeError(f"ARM page mover failed at {cpu.reg_read(UC_ARM_REG_PC):08X}: {error}") from error
    assert cpu.reg_read(UC_ARM_REG_PC) == stop, "ARM mover did not reach the expected exit"
    assert bytes(cpu.mem_read(0xA0100000, span)) == flat[:span], "Physical ROM differs after ARM relocation"
    assert bytes(cpu.mem_read(0xA000F000, 80)) == handoff, "LCD handoff differs"
    assert bytes(cpu.mem_read(control + 0x5200, len(move_table))) == move_table, "Move table was overwritten"
    assert bytes(cpu.mem_read(control + 0x5000, len(args))) == args, "Boot arguments were overwritten"
    results.append({"wrong_checksum": corrupt_checksum,
                    "outcome": "rejected before kernel" if corrupt_checksum else "reached CE6 entry",
                    "full_image_identical": True, "handoff_identical": True})
    print(json.dumps(results[-1]), flush=True)

report = {"passed": True, "scope": "isolated physical page relocation, LCD handoff and final checksum",
          "full_device_boot_validated": False, "pages": pages, "moves": moves, "image_span": span,
          "image_sha256": hashlib.sha256((ROOT / "ce6/OSDesigns/MK500RAM/RelDir/SYMBOLMK500_ARMV4I_Retail/nk.bin").read_bytes()).hexdigest(),
          "ceboot_sha256": hashlib.sha256(raw).hexdigest(),
          "trampoline_source_sha256": hashlib.sha256((ROOT / "loader/trampoline.s").read_bytes()).hexdigest(),
          "cases": results}
(ROOT / "reports/ceboot-pinned-trampoline-validation.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
print("PASS: compiled ARM page mover preserves the complete ROM and rejects a bad checksum", flush=True)
