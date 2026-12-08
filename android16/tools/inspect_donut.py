#!/usr/bin/env python3
"""Inspect the supplied Android 1.6 platform images without mounting them."""
import gzip
import hashlib
import json
from pathlib import Path
import struct

SDK = Path('/home/unix/mk500-android16/sdk/android-1.6_r03-linux')
images = SDK / 'images'
data = gzip.decompress((images / 'ramdisk.img').read_bytes())
offset = 0
entries = []
texts = {}
init = None
while offset + 110 <= len(data):
    header = data[offset:offset + 110]
    if header[:6] != b'070701':
        raise RuntimeError('Unexpected ramdisk CPIO format')
    fields = [int(header[6 + i * 8:14 + i * 8], 16) for i in range(13)]
    size, name_size = fields[6], fields[11]
    name_start = offset + 110
    name = data[name_start:name_start + name_size - 1].decode()
    start = (name_start + name_size + 3) & ~3
    payload = data[start:start + size]
    if name == 'TRAILER!!!':
        break
    entries.append({'name': name, 'mode': oct(fields[1]), 'uid': fields[2], 'gid': fields[3], 'bytes': size})
    if name.endswith(('.rc', '.prop')):
        texts[name] = payload.decode(errors='replace')
    if name == 'init':
        init = {'bytes': size, 'sha256': hashlib.sha256(payload).hexdigest(),
                'ELF_class': payload[4], 'ELF_machine': struct.unpack_from('<H', payload, 18)[0]}
    offset = (start + size + 3) & ~3
system = images / 'system.img'
head = system.read_bytes()[:2112]
result = {'SDK': str(SDK), 'ramdisk': entries, 'init': init,
          'system_bytes': system.stat().st_size, 'system_first_64_bytes': head[:64].hex(),
          'system_OOB_2048_64': head[2048:].hex(), 'configuration': texts}
print(json.dumps(result, indent=2))
