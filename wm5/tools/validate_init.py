"""Check the effective CE init registry before compiling boot hives.

CE launches entries in numeric order and waits for their dependencies.
A forward reference therefore prevents the later dependency from starting.
"""
import re


def validate_init_sequence(source):
    values = {}
    in_init = False
    for line in source.splitlines():
        line = line.strip()
        if line.startswith('[') and line.endswith(']'):
            section = line[1:-1].lower()
            in_init = section == r'hkey_local_machine\init'
            if section == r'-hkey_local_machine\init':
                values.clear()
            continue
        if not in_init:
            continue
        assignment = re.fullmatch(r'"((?:Launch|Depend)\d+)"\s*=\s*(.*)', line, re.I)
        if assignment:
            name, value = assignment.groups()
            name = name.lower()
            if value == '-':
                values.pop(name, None)
            else:
                values[name] = value
    launches = {}
    dependencies = {}
    for name, value in values.items():
        if name.startswith('launch'):
            image = re.fullmatch(r'"([^"]+)"', value)
            if not image:
                raise ValueError('Invalid CE init executable: ' + name)
            launches[int(name[6:])] = image[1]
        else:
            if not value.lower().startswith('hex:'):
                raise ValueError('CE init dependencies must be a WORD array: ' + name)
            try:
                raw = bytes(int(part, 16) for part in value[4:].split(',') if part.strip())
            except ValueError:
                raise ValueError('Invalid CE init dependency bytes: ' + name) from None
            if len(raw) % 2:
                raise ValueError('Odd CE init dependency byte count: ' + name)
            dependencies[int(name[6:])] = [int.from_bytes(raw[i:i + 2], 'little')
                                          for i in range(0, len(raw), 2)]
    if not launches:
        raise ValueError('No CE init launch entries')
    for number, required in dependencies.items():
        if number not in launches:
            raise ValueError('CE init Depend%d has no Launch%d' % (number, number))
        for dependency in required:
            if dependency not in launches:
                raise ValueError('CE init Launch%d waits for missing Launch%d' % (number, dependency))
            if dependency >= number:
                raise ValueError('CE init Launch%d waits for later Launch%d; boot would stop' %
                                 (number, dependency))
    return [{'number': number, 'image': launches[number],
             'dependencies': dependencies.get(number, [])}
            for number in sorted(launches)]
