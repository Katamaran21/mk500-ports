"""Execute the built WM5 ARM mover and inspect its CE5 translation table.

CP15 reads/writes in the table test are intercepted. This does not verify
CE5 LockPages, cache coherence, the MMU transition or a real MK500 boot.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT.parent / 'tools/.test-deps'))
import pefile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R4,
    UC_ARM_REG_R5, UC_ARM_REG_R7, UC_ARM_REG_R10, UC_ARM_REG_R11,
    UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR)

parser = argparse.ArgumentParser()
parser.add_argument('--image', type=Path, default=ROOT / 'build/WM5-A0.bin')
parser.add_argument('--loader-directory', type=Path, default=ROOT / 'loader/out')
parser.add_argument('--report-prefix', default='loader')
options = parser.parse_args()
if not re.fullmatch(r'[a-z0-9_-]+', options.report_prefix):
    raise SystemExit('Invalid report prefix')
OUT = options.loader_directory.resolve()
image_digest = hashlib.sha256(options.image.read_bytes()).digest()
binding = json.loads((OUT / 'binding.json').read_text())
assert binding['image_sha256'] == image_digest.hex(), 'Loader binding belongs to another image'
raw = (OUT / 'WM5BOOT.EXE').read_bytes()
pe = pefile.PE(data=raw)
mapping = (OUT / 'WM5BOOT.map').read_text(errors='replace')
symbols = {m[1]: int(m[2], 16) for m in re.finditer(
    r'\b(MK500TrampolineBegin|MK500TrampolineEnd|MK500CopyMovesBegin|MK500PhysicalFailure|MK500PhysicalHalt)\s+([0-9a-fA-F]{8})\b', mapping)}
assert len(symbols) == 5
begin = symbols['MK500TrampolineBegin']
code = pe.get_data(begin - pe.OPTIONAL_HEADER.ImageBase, symbols['MK500TrampolineEnd'] - begin)
check_raw = (OUT / 'WM5CHECK.EXE').read_bytes()
assert image_digest in raw and image_digest in check_raw, 'Loader does not contain the expected image binding'
check_pe = pefile.PE(data=check_raw)
check_map = (OUT / 'WM5CHECK.map').read_text(errors='replace')
check_begin = int(re.search(r'\bMK500TrampolineBegin\s+([0-9a-fA-F]{8})\b', check_map)[1], 16)
assert check_pe.get_data(check_begin - check_pe.OPTIONAL_HEADER.ImageBase, len(code)) == code
for executable in (pe, check_pe):
    assert executable.FILE_HEADER.Machine == 0x1C2
    assert executable.OPTIONAL_HEADER.Subsystem == 9
    assert (executable.OPTIONAL_HEADER.MajorSubsystemVersion,
            executable.OPTIONAL_HEADER.MinorSubsystemVersion) == (5, 0)
obj = (OUT / 'trampoline.obj').read_bytes()
section_count, optional_bytes = struct.unpack_from('<H', obj, 2)[0], struct.unpack_from('<H', obj, 16)[0]
for i in range(section_count):
    assert struct.unpack_from('<H', obj, 20 + optional_bytes + i * 40 + 32)[0] == 0, 'Copied trampoline has external relocations'

fixture = (OUT / 'host/page-move-fixture.bin').read_bytes()
magic, span, pages, move_count, control, control_bytes, scratch = struct.unpack_from('<7I', fixture)
assert magic == 0x47504B4D and control_bytes == 0x80000
assert control >> 20 != (control + control_bytes - 1) >> 20
cursor = 28
physical = struct.unpack_from(f'<{pages}I', fixture, cursor)
cursor += pages * 4
table = fixture[cursor:cursor + move_count * 12]
cursor += move_count * 12
flat = fixture[cursor:]
assert len(flat) == pages * 4096 and span <= len(flat)
image_pa, entry = 0xA0070000, 0xA1550000
lccr = [0x062018F9, 0x4013053F, 0x110400EF, 0x04F0EF04, 0, 0]
hw = [0x36434B4D, 1, 80, 0, 1, 0x69054118, 0x3A7F, 0x290, 0x59DE75,
      *lccr, 320, 240, 640, 0xA0020000, 153600]
hw[3] = -sum(hw) & 0xFFFFFFFF
handoff = struct.pack('<20I', *hw)
checksum = sum(flat[:span]) & 0xFFFFFFFF
cases = []

for corrupt in (False, True):
    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    cpu.mem_map(0xA0000000, 0x4000000)
    cpu.mem_map(0x44000000, 4096)
    cpu.mem_write(control, b'\x5a' * control_bytes)
    for i, pa in enumerate(physical):
        cpu.mem_write(pa, flat[i * 4096:(i + 1) * 4096])
    cpu.mem_write(control + 0x4000, code)
    cpu.mem_write(control + 0x5200, table)
    cpu.mem_write(control + 0x5100, handoff)
    args = struct.pack('<17I', 0, image_pa, span, entry, control, control,
        control + 0x4000, control + control_bytes - 0x100, control + 0x5100,
        0, 0, 0, checksum ^ int(corrupt), control, control + 0x5000,
        control + 0x5200, move_count)
    cpu.mem_write(control + 0x5000, args)
    before_control = bytes(cpu.mem_read(control, control_bytes))
    cpu.reg_write(UC_ARM_REG_CPSR, 0xD3)
    cpu.reg_write(UC_ARM_REG_R7, control + 0x5000)
    cpu.reg_write(UC_ARM_REG_R10, span)
    cpu.reg_write(UC_ARM_REG_R11, entry)
    cpu.reg_write(UC_ARM_REG_SP, control + control_bytes - 0x100)
    start = control + 0x4000 + symbols['MK500CopyMovesBegin'] - begin
    halt = control + 0x4000 + symbols['MK500PhysicalHalt'] - begin
    cpu.emu_start(start, halt if corrupt else entry, timeout=40_000_000, count=240_000_000)
    assert cpu.reg_read(UC_ARM_REG_PC) == (halt if corrupt else entry)
    assert bytes(cpu.mem_read(image_pa, span)) == flat[:span], 'Image changed during compiled ARM relocation'
    assert bytes(cpu.mem_read(0xA000F000, 80)) == handoff
    after_control = bytes(cpu.mem_read(control, control_bytes))
    scratch_offset = scratch - control
    assert after_control[:scratch_offset] == before_control[:scratch_offset]
    assert after_control[scratch_offset + 4096:] == before_control[scratch_offset + 4096:]
    if corrupt:
        assert bytes(cpu.mem_read(0xA0020000, 153600)) == b'\x00\xf8' * 76800
        assert struct.unpack('<4I', cpu.mem_read(0xA000F800, 16)) == (0xA000F800, 0xA0020000, 0, 153600)
        assert struct.unpack('<I', cpu.mem_read(0x44000200, 4))[0] == 0xA000F800
        assert struct.unpack('<6I', cpu.mem_read(0x44000000, 24)) == ((lccr[0] & ~0x400) | 0x00200079, *lccr[1:5], 0x3F3F3F3F)
    else:
        assert all(cpu.reg_read(r) == 0 for r in (UC_ARM_REG_R0, UC_ARM_REG_R1))
    case = {'bad_checksum': corrupt, 'image_identical': True, 'control_block_preserved': True,
            'outcome': 'red diagnostic panel; kernel not entered' if corrupt else 'reached adapted kernel entry'}
    cases.append(case)
    print(json.dumps(case), flush=True)

# Run the real table-copy instructions while stubbing privileged CP15 accesses.
# Stop before writing TTBR. A mismatch must return to CE5 without any copy.
for changed_ttbr in (False, True):
    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    control_va, source_va, stack_va, return_va = 0x00600000, 0x01000000, 0x02000000, 0x02100000
    cpu.mem_map(control_va, control_bytes)
    cpu.mem_map(source_va, 0x4000)
    cpu.mem_map(stack_va, 0x10000)
    cpu.mem_map(return_va, 4096)
    cpu.mem_write(control_va, b'\x5a' * control_bytes)
    old_table = b''.join(struct.pack('<I', (i << 20) | 0x40E) for i in range(4096))
    cpu.mem_write(source_va, old_table)
    cpu.mem_write(control_va + 0x4000, code)
    expected_ttbr = 0xA0300000
    args = struct.pack('<17I', 0, image_pa, span, entry, control, control,
        control + 0x4000, control + control_bytes - 0x100, control + 0x5100,
        0, source_va, expected_ttbr, checksum, control_va, control + 0x5000,
        control + 0x5200, move_count)
    cpu.mem_write(control_va + 0x5000, args)
    cpu.reg_write(UC_ARM_REG_CPSR, 0x2000001F)
    cpu.reg_write(UC_ARM_REG_R0, control_va + 0x5000)
    cpu.reg_write(UC_ARM_REG_SP, stack_va + 0xFF00)
    cpu.reg_write(UC_ARM_REG_LR, return_va)
    cp15 = {'new_ttbr': None}

    def intercept(uc, address, size, _):
        word = struct.unpack('<I', uc.mem_read(address, 4))[0]
        if word == 0xEE121F10:  # mrc p15, 0, r1, c2, c0, 0
            uc.reg_write(UC_ARM_REG_R1, expected_ttbr + (0x4000 if changed_ttbr else 0))
            uc.reg_write(UC_ARM_REG_PC, address + 4)
        elif word == 0xEE025F10:  # mcr p15, 0, r5, c2, c0, 0
            cp15['new_ttbr'] = uc.reg_read(UC_ARM_REG_R5)
            uc.emu_stop()
        elif word in (0xEE070F9A, 0xEE030F10):  # drain buffer / DACR
            uc.reg_write(UC_ARM_REG_PC, address + 4)

    cpu.hook_add(UC_HOOK_CODE, intercept)
    cpu.emu_start(control_va + 0x4000, return_va, timeout=5_000_000, count=100_000)
    if changed_ttbr:
        assert cpu.reg_read(UC_ARM_REG_PC) == return_va and cpu.reg_read(UC_ARM_REG_R0) == 2
        assert cpu.reg_read(UC_ARM_REG_CPSR) & 0xFF == 0x1F
        assert cpu.reg_read(UC_ARM_REG_SP) == stack_va + 0xFF00
        assert bytes(cpu.mem_read(control_va, 0x4000)) == b'\x5a' * 0x4000
        assert cp15['new_ttbr'] is None
    else:
        assert cp15['new_ttbr'] == control
        expected = bytearray(old_table)
        for section in {control >> 20, (control + control_bytes - 1) >> 20}:
            struct.pack_into('<I', expected, section * 4, (section << 20) | 0xC02)
        assert bytes(cpu.mem_read(control_va, 0x4000)) == expected
    case = {'CE5_TTBR_changed': changed_ttbr,
            'outcome': 'returned safely without table or hardware changes' if changed_ttbr else 'both MiB sections mapped; other L1 entries preserved'}
    cases.append(case)
    print(json.dumps(case), flush=True)

report = {'passed': True, 'scope': 'compiled ARM page mover, checksum rejection, LCD diagnostic and table-copy instructions',
    'physical_device_boot_verified': False, 'CE5_MMU_transition_verified': False,
    'image_span_bytes': span, 'pages': pages, 'moves': move_count,
    'control_bytes': control_bytes, 'control_crosses_MiB_boundary': True,
    'image_sha256': image_digest.hex(),
    'loader_sha256': hashlib.sha256(raw).hexdigest(), 'check_loader_sha256': hashlib.sha256(check_raw).hexdigest(),
    'trampoline_source_sha256': hashlib.sha256((ROOT / 'loader/trampoline.s').read_bytes()).hexdigest(), 'cases': cases}
(ROOT / ('reports/' + options.report_prefix + '-arm-validation.json')).write_text(json.dumps(report, indent=2) + '\n')
print('PASS: WM5 compiled ARM loader checks; real MK500 boot remains to be tested', flush=True)
