"""Bind the isolated WM5 hardware loader to one verified integration image."""
import argparse
from pathlib import Path
import hashlib
import json
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT.parent / 'tools'))
from inspect_images import inspect_bin
from assemble_rom import Memory, HEADER, TOC, FILE, SDK_HARDWARE, ram_root_policy

parser = argparse.ArgumentParser()
parser.add_argument('image', nargs='?', type=Path, default=ROOT / 'build/WM5-A0.bin')
parser.add_argument('--output', type=Path, default=ROOT / 'loader/out')
args = parser.parse_args()
image = args.image.resolve()
original = image.read_bytes()
integration = json.loads(image.with_suffix('.json').read_text())
if (integration.get('laboratory_only') or image.name.upper().startswith('LAB') or
        integration.get('image_sha256') != hashlib.sha256(original).hexdigest() or
        not integration.get('donor_module_code_and_data_preserved')):
    raise SystemExit('Only an uninstrumented, hash-verified hardware integration image may be bound')
info = inspect_bin(original)
if (original[:7] != b'B000FF\n' or info['trailing_bytes'] or
        info['image_start'] != '0x80070000' or len(original) > 32 * 1024 * 1024):
    raise SystemExit('Unexpected WM5 hardware image or size')
flat = bytearray(info['image_length'])
for r in info['records']:
    start = int(r['file_offset'], 16)
    dest = int(r['address'], 16) - 0x80070000
    flat[dest:dest + r['length']] = original[start:start + r['length']]
memory = Memory(flat)
hdr_address = struct.unpack_from('<I', flat, 0x44)[0]
hdr = memory.unpack(hdr_address, HEADER)
if hdr[7] != 0x84000000 or hdr[17] != 0x1C2 or hdr[6] < memory.base + len(flat):
    raise SystemExit('Incorrect MK500 RAM/ROM limits')
names = {memory.string(memory.unpack(hdr_address + 84 + i * 32, TOC)[4]).lower() for i in range(hdr[4])}
forbidden = names & SDK_HARDWARE
ram_root = integration.get('ram_root')
if ram_root:
    expected_root = ram_root_policy(ram_root.get('size_setting'))
    if ram_root != expected_root or 'ramfmd.dll' not in names:
        raise SystemExit('Unsupported RAM-root configuration')
    expected_hives = {entry['name']: entry['sha256'] for entry in integration['registry_replacements']}
    if set(expected_hives) != {'boot.hv', 'default.hv', 'user.hv'}:
        raise SystemExit('RAMFMD requires all three verified RAM-root registry hives')
    for i in range(hdr[12]):
        file = memory.unpack(hdr_address + 84 + hdr[4] * 32 + i * 28, FILE)
        name = memory.string(file[5]).lower()
        if name in expected_hives:
            if file[0] & 0x800 or hashlib.sha256(memory.read(file[6], file[4])).hexdigest() != expected_hives.pop(name):
                raise SystemExit('RAM-root hive differs from the verified integration build')
    if expected_hives:
        raise SystemExit('RAM-root hives missing from ROM')
    forbidden -= {'ramfmd.dll'}
if not {'nk.exe', 'filesys.exe', 'gwes.exe', 'coredll.dll', 'shell32.exe'} <= names or forbidden:
    raise SystemExit('Missing system component or leftover SDK hardware driver')
nk = memory.unpack(hdr_address + 84, TOC)
e32 = memory.read(nk[5], 112)
entry = struct.unpack_from('<I', e32, 8)[0] + struct.unpack_from('<I', e32, 4)[0]
if (nk[7] != 0x81500000 or entry != 0x81550000 or
        entry != int(info['entry'], 16) or e32[12:16] != b'\x05\0\0\0'):
    raise SystemExit('Unexpected rebuilt kernel')
digest = hashlib.sha256(original).digest()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=True)
header = ('/* Exact hardware image binding; laboratory fixtures are rejected. */\n'
          '#ifndef MK500_EXPECTED_IMAGE_H\n#define MK500_EXPECTED_IMAGE_H\n'
          f'#define MK500_EXPECTED_BIN_BYTES {len(original)}u\n'
          'static const unsigned char mk500ExpectedSha256[32] = {' +
          ','.join(f'0x{x:02x}' for x in digest) + '};\n#endif\n')
(out / 'expected_image.h').write_text(header, encoding='ascii')
report = {'image': str(image), 'image_bytes': len(original), 'image_sha256': digest.hex(),
          'entry_PA': f'{entry - 0x80000000 + 0xA0000000:08X}',
          'image_span_bytes': len(flat), 'ROM_modules': hdr[4],
          'factory_flash_driver_in_ROM_lookup': False, 'physical_device_boot_verified': False}
(out / 'binding.json').write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps(report, indent=2))
