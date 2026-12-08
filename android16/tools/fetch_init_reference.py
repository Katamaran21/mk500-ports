#!/usr/bin/env python3
"""Keep the upstream Donut init sources used to read the legacy boot contract."""
import base64
import hashlib
import json
from pathlib import Path
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
tag = 'android-1.6_r2'
base = 'https://android.googlesource.com/platform/system/core/'
dest = ROOT / 'sources/donut-init-reference'
dest.mkdir(exist_ok=True)
records = []
for name in ('init.c', 'builtins.c', 'parser.c', 'devices.c', 'property_service.c', 'util.c'):
    url = base + '+/' + tag + '/init/' + name + '?format=TEXT'
    data = base64.b64decode(urllib.request.urlopen(url, timeout=30).read())
    (dest / name).write_bytes(data)
    records.append({'file': name, 'source': url, 'sha256': hashlib.sha256(data).hexdigest()})
report = {'tag': tag, 'usage': 'Reference only; the boot test uses the supplied SDK init binary', 'files': records}
(dest / 'source-lock.json').write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps({'tag': tag, 'files': len(records), 'directory': str(dest)}))
