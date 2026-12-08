#!/usr/bin/env python3
"""Check the boot migration keeps unrelated Browser preferences byte for byte."""
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
from gui_stage_common import PROJECT, OUTPUT, GUI_REVISION, digest


def main():
    folder = Path('/home/unix/mk500-android16/stage2/tests/browser')
    folder.mkdir(parents=True, exist_ok=True)
    source = PROJECT / 'stage2/test_browser_preferences.c'
    binary = folder / 'preferences-native'
    subprocess.run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror', source, '-o', binary], check=True)
    result = subprocess.run([binary], capture_output=True, text=True, timeout=20)
    expected = 'PASS: 9 Browser preference cases; unrelated values preserved; idempotent migration\n'
    if result.returncode or result.stderr or result.stdout != expected:
        raise RuntimeError('Browser preference regression failed: ' + result.stdout + result.stderr)
    log = OUTPUT / 'browser-preferences-selftest.log'
    log.write_text(result.stdout)
    report = {'passed': True, 'revision': GUI_REVISION, 'cases': 9,
              'created_utc': datetime.now(timezone.utc).isoformat(),
              'execution': 'native GCC; actual ARMv5 migration exercised by full GUI boot',
              'unrelated_preference_bytes_preserved': True, 'idempotent': True,
              'duplicate_or_invalid_login_keys_rejected': True,
              'header_sha256': digest(PROJECT / 'stage2/gui_browser.h'),
              'test_source_sha256': digest(source), 'test_log_sha256': digest(log)}
    (OUTPUT / 'browser-preferences-validation.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report), flush=True)


if __name__ == '__main__':
    main()
