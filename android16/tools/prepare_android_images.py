#!/usr/bin/env python3
"""Convert the supplied Donut YAFFS system to file-backed, legacy ext2.

All filesystem tools operate on regular files beneath the WSL task directory.
This tool never opens an SD device, changes a partition table, or uses MTD.
"""
import gzip
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import stat
import struct
import subprocess

PROJECT = Path(__file__).resolve().parents[1]
STAGE = Path('/home/unix/mk500-android16/stage1')
SDK = Path('/home/unix/mk500-android16/sdk/android-1.6_r03-linux')
OUT = PROJECT / 'build/init-a4'


def digest(path):
    with path.open('rb') as stream:
        value = hashlib.file_digest(stream, 'sha256')
    return value.hexdigest()


def safe_path(root, relative):
    name = PurePosixPath(relative)
    if name.is_absolute() or any(p in ('..', '.') for p in name.parts):
        raise RuntimeError(f'Unsafe archive path: {relative}')
    path = root / name.as_posix()
    if not path.parent.resolve().is_relative_to(root.resolve()):
        raise RuntimeError(f'Archive path leaves staging directory: {relative}')
    return path


def cpio_entries(path):
    data = gzip.decompress(path.read_bytes())
    offset = 0
    while offset + 110 <= len(data):
        header = data[offset:offset + 110]
        if header[:6] != b'070701':
            raise RuntimeError('Unexpected Android ramdisk CPIO format')
        fields = [int(header[6 + i * 8:14 + i * 8], 16) for i in range(13)]
        size, namesize = fields[6], fields[11]
        name_start = offset + 110
        name = data[name_start:name_start + namesize - 1].decode()
        start = (name_start + namesize + 3) & ~3
        if start + size > len(data):
            raise RuntimeError('Truncated Android ramdisk')
        if name == 'TRAILER!!!':
            return
        yield name, fields[1], data[start:start + size]
        offset = (start + size + 3) & ~3


def elf_info(path):
    data = path.read_bytes()
    if data[:6] != b'\x7fELF\x01\x01':
        raise RuntimeError(f'Not a 32-bit little-endian ELF: {path}')
    machine = struct.unpack_from('<H', data, 18)[0]
    if machine != 40:
        raise RuntimeError(f'Not an ARM executable: {path}')
    offset = struct.unpack_from('<I', data, 28)[0]
    entry_bytes, count = struct.unpack_from('<HH', data, 42)
    interpreter = None
    for i in range(count):
        kind, start, _, _, size = struct.unpack_from('<5I', data, offset + i * entry_bytes)
        if kind == 3:
            interpreter = data[start:start + size].rstrip(b'\0').decode()
    return {'bytes': len(data), 'sha256': digest(path), 'machine': 'ARM', 'interpreter': interpreter}


def unpack_system(image, root):
    headers, chunks = {}, {}
    if image.stat().st_size % 2112:
        raise RuntimeError('System image is not 2048+64-byte YAFFS2 pages')
    with image.open('rb') as stream:
        offset = 0
        while page := stream.read(2112):
            sequence, object_id, chunk, count = struct.unpack_from('<4I', page, 2048)
            if sequence == 0xffffffff:
                offset += 2112
                continue
            if chunk & 0x80000000 or object_id & 0xf0000000:
                raise RuntimeError('Unexpected packed YAFFS header tags')
            if chunk == 0:
                kind, parent = struct.unpack_from('<II', page)
                name = page[10:266].split(b'\0', 1)[0].decode()
                mode, uid, gid, atime, mtime, ctime, size, equivalent = struct.unpack_from('<8I', page, 268)
                headers[object_id] = {'kind': kind, 'parent': parent, 'name': name, 'mode': mode,
                    'uid': uid, 'gid': gid, 'mtime': mtime, 'size': size, 'equivalent': equivalent,
                    'alias': page[300:460].split(b'\0', 1)[0].decode() if kind == 2 else ''}
            else:
                if count > 2048:
                    raise RuntimeError('YAFFS data chunk exceeds its page')
                chunks.setdefault(object_id, {})[chunk] = (offset, count)
            offset += 2112
    if headers.get(1, {}).get('kind') != 3:
        raise RuntimeError('YAFFS root object is missing')
    paths = {1: ''}

    def object_path(object_id, chain=()):
        if object_id in paths:
            return paths[object_id]
        if object_id in chain or object_id not in headers:
            raise RuntimeError('Invalid YAFFS directory hierarchy')
        entry = headers[object_id]
        name = entry['name']
        if not name or '/' in name or name in ('.', '..') or '\n' in name or '\r' in name:
            raise RuntimeError(f'Unsafe YAFFS name: {name!r}')
        parent = entry['parent']
        if headers.get(parent, {}).get('kind') != 3:
            raise RuntimeError('YAFFS parent is not a directory')
        base = object_path(parent, chain + (object_id,))
        paths[object_id] = base + ('/' if base else '') + name
        return paths[object_id]

    for object_id in headers:
        object_path(object_id)
    root.mkdir(parents=True, exist_ok=True)
    for object_id in sorted(headers, key=lambda i: paths[i].count('/')):
        entry = headers[object_id]
        if entry['kind'] == 3:
            (root / paths[object_id]).mkdir(parents=True, exist_ok=True)
    metadata = {'/': headers[1]}
    total = files = 0
    with image.open('rb') as stream:
        for object_id, entry in headers.items():
            if object_id == 1:
                continue
            name = paths[object_id]
            path = safe_path(root, name)
            metadata['/' + name] = dict(entry)
            if entry['kind'] == 1:
                if path.is_symlink():
                    raise RuntimeError(f'Refusing to replace a staged link with a regular file: {path}')
                remaining = entry['size']
                with path.open('wb') as output:
                    for chunk in range(1, (remaining + 2047) // 2048 + 1):
                        location, size = chunks.get(object_id, {}).get(chunk, (-1, 0))
                        expected = min(remaining, 2048)
                        if location < 0 or size != expected:
                            raise RuntimeError(f'Missing or short YAFFS chunk: {name} / {chunk}')
                        stream.seek(location)
                        output.write(stream.read(size))
                        remaining -= size
                os.chmod(path, entry['mode'] & 0o777)
                os.utime(path, (entry['mtime'], entry['mtime']))
                total += entry['size']
                files += 1
            elif entry['kind'] not in (2, 3, 4):
                raise RuntimeError(f'Unsupported YAFFS object type: {name} / {entry["kind"]}')
    # Links are created last so archive traversal cannot write through them.
    for object_id, entry in headers.items():
        if entry['kind'] == 2:
            path = safe_path(root, paths[object_id])
            if path.is_symlink():
                if os.readlink(path) != entry['alias']:
                    raise RuntimeError(f'Existing symlink differs: {path}')
            else:
                path.symlink_to(entry['alias'])
        elif entry['kind'] == 4:
            source = safe_path(root, object_path(entry['equivalent']))
            path = safe_path(root, paths[object_id])
            if not path.exists():
                os.link(source, path)
            metadata['/' + paths[object_id]].update({k: headers[entry['equivalent']][k] for k in ('mode', 'uid', 'gid')})
    return metadata, total, files


def image_file(path, size, *, stage=STAGE):
    resolved = path.resolve()
    if not resolved.is_relative_to(stage.resolve()) or path.is_symlink():
        raise RuntimeError('Filesystem target leaves the task directory')
    if path.exists() and not stat.S_ISREG(path.stat().st_mode):
        raise RuntimeError('Filesystem tools require a regular image file')
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open('wb') as stream:
        stream.truncate(size)


def create_ext2(path, size, root, metadata, label, *, stage=STAGE):
    image_file(path, size, stage=stage)
    subprocess.run(['mke2fs', '-q', '-F', '-t', 'ext2', '-b', '4096', '-I', '128', '-m', '0',
        '-O', 'none,filetype,sparse_super,large_file', '-L', label, '-d', str(root), str(path)], check=True)
    lines = []
    for name, entry in metadata.items():
        quoted = '"' + name.replace('\\', '\\\\').replace('"', '\\"') + '"'
        for field in ('uid', 'gid', 'mode'):
            value = oct(entry[field]) if field == 'mode' else str(entry[field])
            # debugfs accepts C-style octal, not Python's 0o prefix.
            if field == 'mode': value = '0' + value[2:]
            lines.append(f'set_inode_field {quoted} {field} {value}')
    commands = path.with_suffix('.metadata.debugfs')
    commands.write_text('\n'.join(lines) + '\n')
    result = subprocess.run(['debugfs', '-w', '-f', str(commands), str(path)], capture_output=True, text=True, check=True)
    path.with_suffix('.metadata.log').write_text(result.stdout + result.stderr)
    check = subprocess.run(['e2fsck', '-fn', str(path)], capture_output=True, text=True)
    path.with_suffix('.fsck.log').write_text(check.stdout + check.stderr)
    if check.returncode:
        raise RuntimeError('Created ext2 image failed filesystem verification')
    with path.open('rb') as stream:
        header = stream.read(2048)
    incompat, rocompat = struct.unpack_from('<II', header, 1024 + 96)
    if incompat & ~2 or rocompat & ~3:
        raise RuntimeError('Image contains features beyond the selected legacy ext2 format')


def main():
    STAGE.mkdir(parents=True, exist_ok=True)
    OUT.mkdir(parents=True, exist_ok=True)
    stock = STAGE / 'stock-ramdisk'
    stock.mkdir(exist_ok=True)
    for name, mode, payload in cpio_entries(SDK / 'images/ramdisk.img'):
        path = safe_path(stock, name)
        if stat.S_ISDIR(mode):
            path.mkdir(parents=True, exist_ok=True)
        elif stat.S_ISREG(mode):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(payload)
            os.chmod(path, mode & 0o777)
        else:
            raise RuntimeError('Unexpected special file in stock Android ramdisk')
    init = elf_info(stock / 'init')
    if init['interpreter'] is not None:
        raise RuntimeError('Expected the stock Android init to be statically linked')
    system_root = STAGE / 'system-root'
    metadata, total, files = unpack_system(SDK / 'images/system.img', system_root)
    properties = dict(line.split('=', 1) for line in (system_root / 'build.prop').read_text().splitlines() if '=' in line and not line.startswith('#'))
    if properties.get('ro.build.version.release') != '1.6' or properties.get('ro.build.version.sdk') != '4':
        raise RuntimeError('System image is not Android 1.6 / API 4')
    binaries = {name: elf_info(system_root / name) for name in ('bin/linker', 'bin/toolbox', 'lib/libc.so')}
    system_bytes = 96 * 1024 * 1024
    if total > 80 * 1024 * 1024:
        raise RuntimeError('Stock system needs a larger filesystem than the selected profile')
    create_ext2(STAGE / 'images/system.ext2', system_bytes, system_root, metadata, 'MK500_SYSTEM')
    data_root = STAGE / 'data-root'
    data_root.mkdir(exist_ok=True)
    data_metadata = {'/': {'uid': 1000, 'gid': 1000, 'mode': 0o40771}}
    for name, uid, gid, mode in [('property', 0, 0, 0o700), ('mk500', 0, 0, 0o755),
        ('local', 2000, 2000, 0o771), ('local/tmp', 2000, 2000, 0o771),
        ('app', 1000, 1000, 0o771), ('app-private', 1000, 1000, 0o771),
        ('data', 1000, 1000, 0o771), ('dalvik-cache', 1000, 1000, 0o771), ('misc', 1000, 9998, 0o1771)]:
        (data_root / name).mkdir(parents=True, exist_ok=True)
        data_metadata['/' + name] = {'uid': uid, 'gid': gid, 'mode': stat.S_IFDIR | mode}
    data_bytes = 64 * 1024 * 1024
    create_ext2(STAGE / 'images/data-seed.ext2', data_bytes, data_root, data_metadata, 'MK500_DATA')
    report = {'revision': 'A4', 'source': {'SDK_zip_sha256': digest(PROJECT / 'sources/android-1.6_r03-linux.zip'),
        'SDK_system_sha256': digest(SDK / 'images/system.img'), 'SDK_ramdisk_sha256': digest(SDK / 'images/ramdisk.img')},
        'android_version': '1.6', 'android_api': 4, 'init': init, 'system_binaries': binaries,
        'system_file_count': files, 'system_payload_bytes': total,
        'system': {'file': 'system.ext2', 'bytes': system_bytes, 'sha256': digest(STAGE / 'images/system.ext2'), 'mount': 'read-only'},
        'data_seed': {'file': 'data.ext2', 'bytes': data_bytes, 'sha256': digest(STAGE / 'images/data-seed.ext2'), 'mount': 'read-write', 'mutable': True},
        'filesystem': 'ext2, 4096-byte blocks, 128-byte inodes, no ext4 features',
        'filesystem_checks_passed': True, 'physical_SD_or_Flash_modified': False,
        'stage_directory': str(STAGE)}
    (OUT / 'android-images.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
