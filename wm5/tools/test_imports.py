"""Verify hardware-loader imports against factory CE5 and DDI imports against WM5.

Export presence is a structural check, not proof of runtime ABI compatibility.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT.parent / 'tools/.test-deps'))
import pefile


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--loader-directory', type=Path, default=ROOT / 'loader/out-a1')
    parser.add_argument('--report-prefix', default='loader-a1')
    parser.add_argument('--touch-directory', type=Path)
    parser.add_argument('--align', type=Path)
    parser.add_argument('--diagnostics-directory', type=Path)
    parser.add_argument('--drivers-directory', type=Path)
    parser.add_argument('--devices-directory', type=Path)
    parser.add_argument('--extended-devices', action='store_true')
    parser.add_argument('--xplorer', type=Path)
    args = parser.parse_args()
    if args.extended_devices and not (args.drivers_directory and args.devices_directory):
        parser.error('Extended devices require the driver and device application directories')
    if not re.fullmatch(r'[a-z0-9_-]+', args.report_prefix):
        raise SystemExit('Invalid report prefix')
    factory = ROOT.parent / 'mk500/fs/Windows'
    donor = ROOT / 'donor/PPC_USA/fs/Windows'
    cases = [
        (args.loader_directory / 'WM5BOOT.EXE', {'coredll.dll': factory / 'coredll.dll'}),
        (args.loader_directory / 'WM5CHECK.EXE', {'coredll.dll': factory / 'coredll.dll'}),
        (ROOT / 'build/display/ddi_hflat.dll',
         {'coredll.dll': donor / 'coredll.dll', 'ceddk.dll': donor / 'ceddk.dll'}),
    ]
    if args.touch_directory:
        cases.extend([
            (args.touch_directory / 'mk500_ac97.dll', {'coredll.dll': donor / 'coredll.dll'}),
            (args.touch_directory / 'mk500touch.dll',
             {'coredll.dll': donor / 'coredll.dll', 'ceddk.dll': donor / 'ceddk.dll',
              'mk500_ac97.dll': args.touch_directory / 'mk500_ac97.dll'}),
        ])
    if args.align:
        cases.append((args.align, {'coredll.dll': donor / 'coredll.dll'}))
    if args.diagnostics_directory:
        cases.extend([(args.diagnostics_directory / name, {'coredll.dll': donor / 'coredll.dll'})
                      for name in ('wm5diag.exe', 'wm5setup.exe')])
    if args.drivers_directory:
        if not args.touch_directory:
            parser.error('The audio driver requires the shared AC97 helper directory')
        providers = {'coredll.dll': donor / 'coredll.dll', 'ceddk.dll': donor / 'ceddk.dll',
                     'mk500_ac97.dll': args.touch_directory / 'mk500_ac97.dll',
                     'sdbus.dll': args.drivers_directory / 'sdbus.dll'}
        cases.extend((args.drivers_directory / (name + '.dll'), providers)
                     for name in ('mk500_keys', 'mk500_wave', 'sdbus', 'mk500_sdhc', 'sdmemory'))
        if args.extended_devices:
            cases.append((args.drivers_directory / 'mk500_eth.dll',
                {'coredll.dll': donor / 'coredll.dll', 'ceddk.dll': donor / 'ceddk.dll',
                 'ndis.dll': donor / 'ndis.dll'}))
            cases.append((args.drivers_directory / 'wm5_netinit.dll',
                {'coredll.dll': donor / 'coredll.dll'}))
    if args.devices_directory:
        cases.extend((args.devices_directory / (name + '.exe'), {'coredll.dll': donor / 'coredll.dll'})
                     for name in ('wm5devices', 'wm5hw'))
        if args.extended_devices:
            cases.append((args.devices_directory / 'wm5net.exe',
                {'coredll.dll': donor / 'coredll.dll', 'iphlpapi.dll': donor / 'iphlpapi.dll',
                 'wininet.dll': donor / 'wininet.dll'}))
    if args.xplorer:
        cases.append((args.xplorer, {'coredll.dll': donor / 'coredll.dll'}))
    checked, references, missing = [], {}, []
    for executable, providers in cases:
        pe = pefile.PE(str(executable))
        machines = (0x1C0, 0x1C2) if args.xplorer and executable.resolve() == args.xplorer.resolve() else (0x1C2,)
        if pe.FILE_HEADER.Machine not in machines or pe.OPTIONAL_HEADER.Subsystem != 9:
            raise SystemExit('Unexpected ARM/CE executable: ' + str(executable))
        resolved = {}
        for name, provider in providers.items():
            dll = pefile.PE(str(provider))
            exports = dll.DIRECTORY_ENTRY_EXPORT.symbols
            resolved[name] = ({entry.name for entry in exports if entry.name},
                              {entry.ordinal for entry in exports})
            references[str(provider)] = digest(provider)
        counts = {}
        for descriptor in getattr(pe, 'DIRECTORY_ENTRY_IMPORT', []):
            name = descriptor.dll.decode('ascii').lower()
            counts[name] = len(descriptor.imports)
            for imported in descriptor.imports:
                exported = resolved.get(name)
                found = exported is not None and (
                    imported.name in exported[0] if imported.name else imported.ordinal in exported[1])
                if not found:
                    missing.append({'binary': str(executable), 'dll': name,
                                    'import': imported.name.decode('ascii') if imported.name else imported.ordinal})
        if not counts:
            raise SystemExit('No imports found in ' + str(executable))
        checked.append({'path': str(executable.resolve()), 'sha256': digest(executable),
                        'machine': hex(pe.FILE_HEADER.Machine), 'imports': counts})
    report = {'passed': not missing, 'scope': 'export presence in factory CE5 / WM5 donor DLLs',
              'physical_device_boot_verified': False, 'checked_binaries': checked,
              'extended_devices': args.extended_devices, 'xplorer_included': bool(args.xplorer),
              'reference_dll_sha256': references, 'missing_imports': missing}
    path = ROOT / ('reports/' + args.report_prefix + '-import-validation.json')
    path.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(report, indent=2), flush=True)
    if missing:
        raise SystemExit('Unresolved hardware-loader or display-driver imports')


if __name__ == '__main__':
    main()
