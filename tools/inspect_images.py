import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys


class ImageError(ValueError):
    pass


def hx(value):
    return f"0x{value:08X}"


def unpack(data, offset, fmt):
    if offset < 0 or offset + struct.calcsize(fmt) > len(data):
        raise ImageError(f"Truncated structure at file offset {hx(offset)}")
    return struct.unpack_from(fmt, data, offset)


def inspect_bin(data):
    start, length = unpack(data, 7, "<II")
    if not length or start + length > 0x100000000:
        raise ImageError("Invalid B000FF image range")
    cursor = 15
    records = []
    while True:
        address, size, checksum = unpack(data, cursor, "<III")
        cursor += 12
        if address == 0:
            if checksum != 0:
                raise ImageError("Nonzero checksum in the end record")
            entry = size
            break
        if not size or address < start or address + size > start + length:
            raise ImageError(f"Record {len(records)} is outside the image range")
        if cursor + size > len(data):
            raise ImageError(f"Truncated payload in record {len(records)}")
        actual = sum(memoryview(data)[cursor:cursor + size]) & 0xFFFFFFFF
        if actual != checksum:
            raise ImageError(f"Record {len(records)} checksum {hx(actual)} != {hx(checksum)}")
        records.append({"address": hx(address), "length": size,
                        "file_offset": hx(cursor), "checksum": hx(checksum)})
        cursor += size
        if len(records) > 65536:
            raise ImageError("Too many image records")
    if not records:
        raise ImageError("Image has no records")
    if not any(int(r["address"], 16) <= entry < int(r["address"], 16) + r["length"]
               for r in records):
        raise ImageError("Entry point is outside the loaded records")
    ordered = sorted(records, key=lambda r: int(r["address"], 16))
    for left, right in zip(ordered, ordered[1:]):
        if int(left["address"], 16) + left["length"] > int(right["address"], 16):
            raise ImageError("Image records overlap")
    return {"format": "B000FF", "image_start": hx(start), "image_length": length,
            "image_end": hx(start + length), "entry": hx(entry),
            "record_count": len(records), "checksums_valid": True,
            "payload_bytes": sum(r["length"] for r in records),
            "trailing_bytes": len(data) - cursor, "records": records}


def rom_string(data, address, flash_va):
    offset = address - flash_va
    if offset < 0 or offset >= len(data):
        raise ImageError(f"ROM string address {hx(address)} is outside flash")
    end = data.find(b"\0", offset, min(offset + 256, len(data)))
    if end < 0:
        raise ImageError(f"Unterminated ROM string at {hx(address)}")
    try:
        return data[offset:end].decode("ascii")
    except UnicodeDecodeError as error:
        raise ImageError(f"Invalid module name at {hx(address)}") from error


def address_tables(data):
    signature = struct.pack("<II", 0x8C000000, 0xA0000000)
    results = []
    search_from = 0
    while (offset := data.find(signature, search_from)) >= 0:
        search_from = offset + 1
        if offset % 4:
            continue
        entries = []
        for index in range(64):
            cursor = offset + index * 12
            if cursor + 12 > len(data):
                break
            va, pa, megabytes = unpack(data, cursor, "<III")
            if (va, pa, megabytes) == (0, 0, 0):
                if len(entries) >= 2:
                    results.append({"file_offset": hx(offset), "entries": entries})
                break
            if not 0x80000000 <= va < 0xA0000000 or va % 0x100000:
                break
            if pa % 0x100000 or not 1 <= megabytes <= 512:
                break
            size = megabytes * 0x100000
            if va + size > 0x100000000 or pa + size > 0x100000000:
                break
            entries.append({"va": hx(va), "pa": hx(pa),
                            "size_mib": megabytes, "size_bytes": size})
    return results


def translated(address, tables):
    if tables:
        for entry in tables[0]["entries"]:
            va, pa = int(entry["va"], 16), int(entry["pa"], 16)
            if va <= address < va + entry["size_bytes"]:
                return hx(pa + address - va)
    return None


def inspect_flash(data, flash_va=0x80000000):
    if flash_va + len(data) > 0x100000000:
        raise ImageError("Flash mapping overflows the address space")
    images = []
    tables = address_tables(data)
    search_from = 0
    while (signature := data.find(b"ECEC", search_from)) >= 0:
        search_from = signature + 1
        if signature < 0x40 or signature % 0x1000 != 0x40:
            continue
        base_offset = signature - 0x40
        header_va, = unpack(data, signature + 4, "<I")
        header_offset = header_va - flash_va
        if not 0 <= header_offset <= len(data) - 84:
            continue
        fields = unpack(data, header_offset, "<17I2H3I")
        first, last, count = fields[2:5]
        if first != flash_va + base_offset or not first < last <= flash_va + len(data):
            continue
        if not 0 < count <= 4096 or header_offset + 84 + count * 32 > len(data):
            continue
        modules = []
        for index in range(count):
            toc = unpack(data, header_offset + 84 + index * 32, "<8I")
            name = rom_string(data, toc[4], flash_va)
            e32_offset = toc[5] - flash_va
            objects, flags, entry_rva, image_base, major, minor = unpack(
                data, e32_offset, "<HHIIHH")
            modules.append({"name": name, "load_va": hx(toc[7]),
                            "e32_file_offset": hx(e32_offset),
                            "image_base": hx(image_base), "entry_va": hx(image_base + entry_rva),
                            "subsystem_version": [major, minor], "objects": objects})
        files = []
        file_table = header_offset + 84 + count * 32
        file_count = fields[12]
        if file_count > 65536 or file_table + file_count * 28 > len(data):
            raise ImageError("Invalid ROM file table")
        for index in range(file_count):
            entry = unpack(data, file_table + index * 28, "<7I")
            files.append(rom_string(data, entry[5], flash_va))
        ram = fields[5:8]
        image = {"file_offset": hx(base_offset), "romhdr_file_offset": hx(header_offset),
                 "romhdr_va": hx(header_va), "image_start_va": hx(first),
                 "image_end_va": hx(last), "image_span_bytes": last - first,
                 "module_count": count, "file_count": fields[12],
                 "cpu_type": hx(fields[17]), "ram_start_va": hx(ram[0]),
                 "ram_free_va": hx(ram[1]), "ram_end_va_exclusive": hx(ram[2]),
                 "ram_start_pa": translated(ram[0], tables),
                 "ram_free_pa": translated(ram[1], tables),
                 "ram_end_pa_exclusive": translated(ram[2], tables),
                 "ram_range_bytes": ram[2] - ram[0],
                 "kernel_modules": [m for m in modules if m["name"].lower() == "nk.exe"],
                 "module_names": [m["name"] for m in modules], "file_names": files}
        images.append(image)
    if not images:
        raise ImageError("No valid flat CE ROMs found; this is not a supported MK500 flash dump")
    return {"format": "MK500 flat flash dump", "flash_va_base": hx(flash_va),
            "rom_images": images, "oem_address_tables": tables,
            "ram_note": "An OEM mapping size is not evidence of installed or usable RAM."}


def inspect(path, flash_va=0x80000000):
    data = path.read_bytes()
    result = inspect_bin(data) if data.startswith(b"B000FF\n") else inspect_flash(data, flash_va)
    return {"file": path.name, "bytes": len(data),
            "sha256": hashlib.sha256(data).hexdigest(), **result}


def main():
    parser = argparse.ArgumentParser(description="Read-only inspection of CE BIN files and MK500 flash dumps")
    parser.add_argument("image", type=Path)
    parser.add_argument("--flash-va-base", type=lambda v: int(v, 0), default=0x80000000)
    parser.add_argument("--output", type=Path, help="Save JSON instead of printing it")
    args = parser.parse_args()
    try:
        if args.output and args.output.resolve() == args.image.resolve():
            raise ImageError("The output path must differ from the firmware input")
        result = inspect(args.image, args.flash_va_base)
        rendered = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
        if args.output:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(rendered, encoding="utf-8")
            print(f"Saved {args.output}")
        else:
            print(rendered, end="")
    except (OSError, ImageError) as error:
        print(f"Inspection failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
