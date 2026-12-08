#!/usr/bin/env python3
"""Combine an unmodified WM5 ROM with a separately linked MK500 kernel.

Only genuine PE HIGHLOW relocations are applied to the new kernel. Donor
module code, RVAs, real addresses and prebound import tables remain intact.
The ROMHDR, TOC, FILES, O32 and COPY structures are rebuilt explicitly.
This is an integration experiment, not a validated WM5 adaptation kit.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT.parent / 'tools'))
sys.path.insert(0, str(ROOT.parent / 'tools/.test-deps'))
import pefile
from inspect_images import inspect_bin

DONOR_SHA256 = '7e5476179912538d9ce1bd4e03fadb966e4e4e3f5cf7213e98c69b487376d840'
BASE = 0x80070000
KERNEL_BASE = 0x81500000
RAM_END = 0x84000000
HEADER = struct.Struct('<17I2H3I')
TOC = struct.Struct('<8I')
FILE = struct.Struct('<7I')
O32 = struct.Struct('<6I')
COPY = struct.Struct('<4I')
MAX_BYTES = 32 * 1024 * 1024

# Remove SDK hardware modules from ROM lookup before running its FileSys.
# The same binaries remain at their original addresses, but cannot be loaded
# by name as device drivers. Software services (NDIS, PCMCIABus) are separate.
SDK_HARDWARE = {
    'deviceemulator_lcd.dll', 'pcc_smdk2410.dll', 'vcefsd.dll', 'emulserv.dll',
    'dmatrans.dll', 'pwrbtn2410.dll', 'serial_smdk2410.dll', 'nleddrvr.dll',
    'emulatorstub.exe', 'touch.dll', 's3c2410x_wavedev.dll', 'kbdmouse.dll',
    'smflash.dll', 'smflash2.dll', 'sdhc_sc2410.dll', 'sc2410usbfn.dll',
    'ohci2.dll', 'irda2410.dll', 'battdrvr.dll', 'amdnord.dll', 'ramfmd.dll'
}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def align(value, size=4096):
    return (value + size - 1) & -size


class Memory:
    def __init__(self, data, base=BASE):
        self.data, self.base = bytearray(data), base

    def read(self, address, size):
        offset = address - self.base
        if offset < 0 or size < 0 or offset + size > len(self.data):
            raise ValueError(f'ROM range outside image: {address:08x}+{size:x}')
        return bytes(self.data[offset:offset + size])

    def unpack(self, address, definition):
        return definition.unpack(self.read(address, definition.size))

    def write(self, address, value):
        offset = address - self.base
        if offset < 0 or offset + len(value) > len(self.data):
            raise ValueError('Write outside constructed ROM')
        self.data[offset:offset + len(value)] = value

    def append(self, value, alignment=4):
        offset = align(len(self.data), alignment)
        self.data.extend(b'\0' * (offset - len(self.data)))
        self.data.extend(value)
        return self.base + offset

    def string(self, address):
        offset = address - self.base
        if not 0 <= offset < len(self.data):
            raise ValueError('Name outside ROM')
        end = self.data.index(0, offset, min(offset + 256, len(self.data)))
        return self.data[offset:end].decode('ascii')


def load_donor(path):
    original = path.read_bytes()
    if sha(original) != DONOR_SHA256:
        raise ValueError('Unexpected donor image; refusing to integrate it')
    info = inspect_bin(original)
    if info['trailing_bytes'] or int(info['image_start'], 16) != BASE:
        raise ValueError('Unexpected donor container')
    flat = bytearray(info['image_length'])
    for record in info['records']:
        offset = int(record['address'], 16) - BASE
        start = int(record['file_offset'], 16)
        flat[offset:offset + record['length']] = original[start:start + record['length']]
    memory = Memory(flat)
    signature, hdr_address = struct.unpack('<II', memory.read(BASE + 0x40, 8))
    if signature != 0x43454345:
        raise ValueError('Missing CE ROM signature')
    hdr = list(memory.unpack(hdr_address, HEADER))
    if hdr[2] != BASE or hdr[3] != BASE + len(flat) or not 1 <= hdr[4] <= 1024:
        raise ValueError('Invalid donor ROMHDR')
    modules = [list(memory.unpack(hdr_address + 84 + i * 32, TOC)) for i in range(hdr[4])]
    if memory.string(modules[0][4]).lower() != 'nk.exe':
        raise ValueError('First donor module must be its kernel')
    files = [list(memory.unpack(hdr_address + 84 + hdr[4] * 32 + i * 28, FILE))
             for i in range(hdr[12])]
    copies = [memory.unpack(hdr[9] + i * 16, COPY) for i in range(hdr[8])]
    return memory, hdr, modules, files, copies, info


def kernel_rom(path, map_path):
    original = path.read_bytes()
    pe = pefile.PE(data=original)
    if pe.FILE_HEADER.Machine != 0x1C2 or getattr(pe, 'DIRECTORY_ENTRY_IMPORT', []):
        raise ValueError('Kernel must be ARMV4I without external DLL imports')
    kdata = [s for s in pe.sections if s.Name.rstrip(b'\0') == b'.KDATA']
    if len(kdata) != 1 or (KERNEL_BASE + kdata[0].VirtualAddress) & 0xFFFF:
        raise ValueError('ARM KernelStart requires .KDATA aligned to a 64 KiB large page')
    relocations = [entry for block in getattr(pe, 'DIRECTORY_ENTRY_BASERELOC', []) for entry in block.entries]
    active = [entry for entry in relocations if entry.type]
    if not active or any(entry.type != 3 for entry in active):
        raise ValueError('Kernel requires genuine HIGHLOW relocation records')
    old_base = pe.OPTIONAL_HEADER.ImageBase
    before = pe.get_memory_mapped_image()
    pe.relocate_image(KERNEL_BASE)
    after = pe.get_memory_mapped_image()
    delta = KERNEL_BASE - old_base
    for entry in active:
        old = struct.unpack_from('<I', before, entry.rva)[0]
        new = struct.unpack_from('<I', after, entry.rva)[0]
        if new != (old + delta) & 0xFFFFFFFF:
            raise ValueError('Kernel relocation verification failed')
    section_list = [s for s in pe.sections if s.Name.rstrip(b'\0') != b'.reloc']
    end = align(max(s.VirtualAddress + max(s.Misc_VirtualSize, s.SizeOfRawData) for s in section_list))
    kernel = bytearray(after[:end])
    text = map_path.read_text(errors='strict')
    hit = re.findall(r'\b\d+:\w+\s+pTOC\s+([0-9A-Fa-f]{8})\b', text)
    if len(hit) != 1:
        raise ValueError('Kernel MAP must identify exactly one pTOC symbol')
    p_toc_rva = int(hit[0], 16) - old_base
    if struct.unpack_from('<I', kernel, p_toc_rva)[0] != 0xFFFFFFFF:
        raise ValueError('Unexpected initial pTOC value')
    o32 = []
    for section in section_list:
        rva = section.VirtualAddress
        size = section.Misc_VirtualSize
        o32.append([size, rva, min(size, section.SizeOfRawData),
                    KERNEL_BASE + rva, KERNEL_BASE + rva, section.Characteristics])
    opt = pe.OPTIONAL_HEADER
    e32 = bytearray(struct.pack('<HHIIHHIIIII', len(o32), pe.FILE_HEADER.Characteristics,
        opt.AddressOfEntryPoint, KERNEL_BASE, opt.MajorSubsystemVersion, opt.MinorSubsystemVersion,
        opt.SizeOfStackReserve, end, 0, 0, pe.FILE_HEADER.TimeDateStamp))
    for i in range(9):
        directory = opt.DATA_DIRECTORY[i]
        e32.extend(struct.pack('<II', directory.VirtualAddress, directory.Size)
                   if i not in (5, 6) else bytes(8))
    # CE ROM kernel entries conventionally expose the Windows CE subsystem.
    e32.extend(struct.pack('<HH', 9, 0))
    if len(e32) != 112:
        raise AssertionError('Incorrect CE5 e32_rom layout')
    return kernel, e32, o32, p_toc_rva, KERNEL_BASE + opt.AddressOfEntryPoint, len(active), sha(original)


def ram_root_policy(size):
    if size not in (0x200000, 0x500000):
        raise ValueError('Only the bounded 2 or 5 MiB RAM-root profiles are supported')
    return {'driver': 'ramfmd.dll', 'address': 0, 'size_setting': size,
            'num_blocks': size // 4096, 'sectors_per_block': 8, 'bytes_per_sector': 512,
            'media_bytes': size, 'hardware_storage_enabled': False, 'volatile': True}


def validate_ram_root_registry(registry_dir):
    """Accept RAMFMD only with the hash-bound, RAM-only registry configuration."""
    if registry_dir is None:
        raise ValueError('RAMFMD requires separately compiled RAM-root registry hives')
    report = json.loads((registry_dir / 'registry.json').read_text())
    expected = ram_root_policy(report.get('ram_root', {}).get('size_setting'))
    if report.get('ram_root') != expected or report.get('boot_flags') != 1:
        raise ValueError('RAMFMD registry must use the bounded, allocated volatile RAM disk')
    if sha((registry_dir / 'reginit.ini').read_bytes()) != report['source_sha256']:
        raise ValueError('RAM-root registry source changed after compilation')
    for entry in report['files']:
        if entry['name'] not in ('boot.hv', 'default.hv', 'user.hv'):
            raise ValueError('Unexpected registry hive')
        if sha((registry_dir / entry['name']).read_bytes()) != entry['sha256']:
            raise ValueError('RAM-root registry hive changed after compilation')
    if {entry['name'] for entry in report['files']} != {'boot.hv', 'default.hv', 'user.hv'}:
        raise ValueError('Incomplete RAM-root registry build')
    return expected


def assemble(donor, kernel_path, map_path, destination, registry_dir=None, extra_files=(), ram_root=False,
             allow_unsigned_apps=False):
    root_policy = validate_ram_root_registry(registry_dir) if ram_root else None
    kernel_metadata = None
    metadata_path = kernel_path.parent / 'kernel-build.json'
    if metadata_path.exists():
        kernel_metadata = json.loads(metadata_path.read_text(encoding='utf-8-sig'))
        if (kernel_metadata['kernel_sha256'] != sha(kernel_path.read_bytes()) or
                kernel_metadata['map_sha256'] != sha(map_path.read_bytes())):
            raise ValueError('Kernel changed after the recorded build')
    memory, hdr, modules, files, copies, info = load_donor(donor)
    original = bytes(memory.data)
    kernel, e32, o32, p_toc_rva, entry, relocation_count, kernel_sha = kernel_rom(kernel_path, map_path)
    if BASE + len(memory.data) > KERNEL_BASE:
        raise ValueError('New kernel overlaps donor bytes')
    memory.data.extend(b'\0' * (KERNEL_BASE - BASE - len(memory.data)))
    memory.data.extend(kernel)
    replaced_files = []
    if registry_dir:
        for name in ('boot.hv', 'default.hv', 'user.hv'):
            value = (registry_dir / name).read_bytes()
            if len(value) < 4096 or value[8:12] != b'EKIM':
                raise ValueError('Invalid replacement registry hive')
            entries = [f for f in files if memory.string(f[5]).lower() == name]
            if len(entries) != 1:
                raise ValueError('Expected exactly one ROM file entry for ' + name)
            f = entries[0]
            f[0] &= ~0x800  # raw bytes; no CE compression flag
            f[3] = f[4] = len(value)
            f[6] = memory.append(value, 4096)
            replaced_files.append({'name': name, 'bytes': len(value), 'sha256': sha(value)})
    for path in extra_files:
        name = path.name.lower()
        if any(memory.string(f[5]).lower() == name for f in files):
            raise ValueError('Extra ROM file would replace an existing file: ' + name)
        value = path.read_bytes()
        name_address = memory.append(name.encode('ascii') + b'\0')
        load_address = memory.append(value, 4096)
        files.append([0x7, 0, 0, len(value), len(value), name_address, load_address])
    e32_address = memory.append(e32)
    o32_address = memory.append(b''.join(O32.pack(*s) for s in o32))
    new_nk = modules[0].copy()
    new_nk[3], new_nk[5], new_nk[6], new_nk[7] = kernel_path.stat().st_size, e32_address, o32_address, KERNEL_BASE
    kept, removed = [new_nk], []
    for module in modules[1:]:
        name = memory.string(module[4])
        if name.lower() in SDK_HARDWARE and not (ram_root and name.lower() == 'ramfmd.dll'):
            removed.append(name)
        else:
            kept.append(module)
    # Keep donor COPY destinations intact. Its old kernel data is unused,
    # but retaining the original copy table also preserves HD/OSAXS sections.
    copy_address = memory.append(b''.join(COPY.pack(*s) for s in copies))
    new_header_address = memory.append(bytes(84 + len(kept) * 32 + len(files) * 28))
    end = BASE + len(memory.data)
    hdr[3], hdr[4], hdr[12] = end, len(kept), len(files)
    hdr[5], hdr[6], hdr[7] = 0x814A0000, align(end, 0x10000), RAM_END
    hdr[8], hdr[9] = len(copies), copy_address
    hdr[10], hdr[11] = 0, 0
    if allow_unsigned_apps and not (kernel_metadata and kernel_metadata.get('AllowUnsignedApps')):
        raise ValueError('Unsigned application profile requires its separately verified kernel build')
    if bool(kernel_metadata and kernel_metadata.get('AllowUnsignedApps')) != bool(allow_unsigned_apps):
        raise ValueError('Image application policy differs from the kernel build')
    hdr[14] = 0x10101010
    hdr[19] = 0  # No Samsung/DeviceEmulator OEM extension chain.
    memory.write(new_header_address, HEADER.pack(*hdr))
    for i, module in enumerate(kept):
        memory.write(new_header_address + 84 + i * 32, TOC.pack(*module))
    for i, file in enumerate(files):
        memory.write(new_header_address + 84 + len(kept) * 32 + i * 28, FILE.pack(*file))
    memory.write(KERNEL_BASE + p_toc_rva, struct.pack('<I', new_header_address))
    memory.write(BASE + 0x44, struct.pack('<II', new_header_address, new_header_address - BASE))
    if len(memory.data) > MAX_BYTES or hdr[6] >= RAM_END:
        raise ValueError('Image exceeds MK500 size or memory limit')
    allowed = {i for i in range(0x44, 0x4C)}
    changed = [i for i, (old, new) in enumerate(zip(original, memory.data)) if old != new]
    if any(i not in allowed for i in changed):
        raise AssertionError('A donor code/data byte was changed')
    for copy in copies:
        memory.read(copy[0], copy[2])
        if not 0x814A0000 <= copy[1] < KERNEL_BASE or copy[1] + copy[3] > KERNEL_BASE:
            raise ValueError('Donor COPY destination overlaps new kernel')
    output = bytearray(b'B000FF\n' + struct.pack('<II', BASE, len(memory.data)))
    for offset in range(0, len(memory.data), 65536):
        block = memory.data[offset:offset + 65536]
        output.extend(struct.pack('<III', BASE + offset, len(block), sum(block) & 0xFFFFFFFF))
        output.extend(block)
    output.extend(struct.pack('<III', 0, entry, 0))
    inspection = inspect_bin(output)
    extra_details = []
    for path in extra_files:
        matching = [f for f in files if memory.string(f[5]).lower() == path.name.lower()]
        if len(matching) != 1:
            raise ValueError('Extra ROM file lookup is ambiguous: ' + path.name)
        f = matching[0]
        stored = memory.read(f[6], f[4])
        if f[0] & 0x800 or f[3] != f[4] or stored != path.read_bytes():
            raise ValueError('Extra ROM file differs from its source: ' + path.name)
        extra_details.append({'name': path.name.lower(), 'bytes': len(stored),
                              'sha256': sha(stored)})
    touch_build = any(p.name.lower() == 'mk500touch.dll' for p in extra_files)
    system_build = any(p.name.lower() == 'wm5setup.exe' for p in extra_files)
    devices_build = any(p.name.lower() == 'wm5devices.exe' for p in extra_files)
    extended_build = any(p.name.lower() == 'wm5net.exe' for p in extra_files)
    registry_lab = bool(registry_dir and json.loads((registry_dir / 'registry.json').read_text()).get('laboratory_only'))
    report = {
        'stage': ('A5 SD applications, audio and Ethernet hardware test' if extended_build else
                  'A4 SD, sound and body keys hardware test' if devices_build else
                  'A3 application compatibility and memory hardware test' if system_build else
                  'A2 touchscreen and calibration hardware test' if touch_build else
                  'A1 registry integration experiment; GUI unverified' if registry_dir else
                  'A0 integration experiment; no device-ready GUI claim'),
        'laboratory_only': registry_lab or bool(kernel_metadata and
                                (kernel_metadata['MapTrace'] or kernel_metadata.get('StartupTrace', False) or kernel_metadata.get('ApiTrace', False) or kernel_metadata.get('ServiceFaultTrace', False))),
        'hardware_package_allowed': bool(not registry_lab and kernel_metadata and not
                                        (kernel_metadata['MapTrace'] or kernel_metadata.get('StartupTrace', False) or kernel_metadata.get('ApiTrace', False) or kernel_metadata.get('ServiceFaultTrace', False))),
        'kernel_build_metadata': str(metadata_path) if kernel_metadata else None,
        'donor_sha256': DONOR_SHA256, 'kernel_pe_sha256': kernel_sha,
        'image_sha256': sha(output), 'image_bytes': len(output), 'span_bytes': len(memory.data),
        'genuine_kernel_HIGHLOW_relocations_verified': relocation_count,
        'donor_module_code_and_data_preserved': True,
        'donor_changed_offsets': changed, 'sdk_hardware_modules_removed': removed,
        'registry_replacements': replaced_files,
        'registry_directory': str(registry_dir.resolve()) if registry_dir else None,
        'ram_root': root_policy,
        'boot_flags': int(bool(root_policy)),
        'kernel_flags': hdr[13],
        'allow_unsigned_apps': bool(allow_unsigned_apps),
        'external_application_trust': 'FileSys decision; unsigned regular files may RUN (1)' if allow_unsigned_apps else 'FileSys certificate decision',
        'extra_ROM_files': [p.name for p in extra_files],
        'extra_ROM_file_details': extra_details,
        'boot_version': 'CE 5.0 kernel; WM5 CE5.1 userspace compatibility unconfirmed',
        'romhdr': f'{new_header_address:08X}', 'entry_VA': f'{entry:08X}',
        'entry_PA': f'{entry - 0x80000000 + 0xA0000000:08X}',
        'ROM_modules': len(kept), 'ROM_files': len(files),
        'RAM_free_start_VA': f'{hdr[6]:08X}', 'RAM_end_VA': f'{RAM_END:08X}',
        'checksums_valid': inspection['checksums_valid'],
        'actual_free_RAM_and_GUI_boot': 'not tested', 'factory_flash_written': False
    }
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(output)
    destination.with_suffix('.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--donor', type=Path, default=ROOT / 'images/PPC_USA.bin')
    parser.add_argument('--kernel', type=Path, default=ROOT / 'build/kernel/nk.exe')
    parser.add_argument('--map', type=Path, default=ROOT / 'build/kernel/nk.map')
    parser.add_argument('--output', type=Path, default=ROOT / 'build/WM5-A0.bin')
    parser.add_argument('--registry-hives', type=Path)
    parser.add_argument('--file', type=Path, action='append', default=[])
    parser.add_argument('--ram-root', action='store_true')
    parser.add_argument('--allow-unsigned-apps', action='store_true',
                        help='Allow RAM/SD FILE applications with CE5 RUN trust; keep PE/CPU/version checks')
    args = parser.parse_args()
    assemble(args.donor, args.kernel, args.map, args.output, args.registry_hives, args.file, args.ram_root,
             args.allow_unsigned_apps)
