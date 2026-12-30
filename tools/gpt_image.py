#!/usr/bin/env python3
"""Create a GPT disk image using sgdisk, publishing only validated images."""

import os
import re
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib

SECTOR = 512
ENTRY_COUNT = 128
ENTRY_SIZE = 128
TYPES = {
    "BOOT": uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b"),
    "APFS": uuid.UUID("7c3457ef-0000-11aa-aa11-00306543ecac"),
}


def size_bytes(text):
    match = re.fullmatch(r"([0-9]+)([KMGT]?)(?:B)?", text, re.IGNORECASE)
    if not match:
        raise ValueError("invalid size: " + text)
    unit = match.group(2).upper()
    value = int(match.group(1)) * (1024 ** ("KMGT".index(unit) + 1) if unit else 1)
    if value == 0 or value % SECTOR or value > (1 << 63) - 1:
        raise ValueError("size must be positive, sector-aligned and fit in 63 bits: " + text)
    return value


def parse_partitions(text, sectors):
    parts = []
    for spec in text.split():
        fields = spec.split(":")
        if len(fields) != 3 or fields[0] not in TYPES:
            raise ValueError("partition must be BOOT:START:SIZE or APFS:START:SIZE")
        name, start, size = fields
        first = size_bytes(start) // SECTOR
        last = first + size_bytes(size) // SECTOR - 1
        if first < 34 or last > sectors - 34:
            raise ValueError("partition outside usable GPT bounds")
        if any(first <= end and last >= begin for _, begin, end in parts):
            raise ValueError("overlapping partitions")
        parts.append((name, first, last))
    if not parts or len(parts) > ENTRY_COUNT:
        raise ValueError("require between 1 and 128 partitions")
    return parts


def validate(path, sectors, parts):
    """Verify both GPT copies, their CRCs, pointers and requested entries."""
    with open(path, "rb") as image:
        if os.fstat(image.fileno()).st_size != sectors * SECTOR:
            raise ValueError("incorrect image size")

        def read_at(offset, length):
            image.seek(offset)
            data = image.read(length)
            if len(data) != length:
                raise ValueError("short GPT read")
            return data

        mbr = read_at(0, SECTOR)
        if mbr[510:512] != b"\x55\xaa" or mbr[450] != 0xee:
            raise ValueError("invalid protective MBR")
        tables = []
        disk_guids = []
        for current, other, table_lba in ((1, sectors - 1, 2),
                                           (sectors - 1, 1, sectors - 33)):
            header = read_at(current * SECTOR, SECTOR)
            sig, revision, hsize, checksum, reserved, here, alternate, first, last, guid, entries, count, esize, ecrc = struct.unpack_from("<8sIIIIQQQQ16sQIII", header)
            if (sig != b"EFI PART" or revision != 0x10000 or hsize != 92 or reserved or
                    here != current or alternate != other or first != 34 or last != sectors - 34 or
                    entries != table_lba or count != ENTRY_COUNT or esize != ENTRY_SIZE):
                raise ValueError("invalid GPT header or bounds")
            check_header = bytearray(header[:hsize])
            struct.pack_into("<I", check_header, 16, 0)
            if zlib.crc32(check_header) != checksum:
                raise ValueError("invalid GPT header checksum")
            table = read_at(entries * SECTOR, count * esize)
            if zlib.crc32(table) != ecrc:
                raise ValueError("invalid GPT partition checksum")
            tables.append(table)
            disk_guids.append(guid)
        if tables[0] != tables[1] or disk_guids[0] != disk_guids[1] or disk_guids[0] == bytes(16):
            raise ValueError("GPT copies differ")
        for index in range(ENTRY_COUNT):
            entry = tables[0][index * ENTRY_SIZE:(index + 1) * ENTRY_SIZE]
            if index >= len(parts):
                if entry != bytes(ENTRY_SIZE):
                    raise ValueError("unexpected partition")
                continue
            name, begin, end = parts[index]
            if (entry[:16] != TYPES[name].bytes_le or entry[16:32] == bytes(16) or
                    struct.unpack_from("<QQQ", entry, 32) != (begin, end, 0) or
                    entry[56:128].decode("utf-16le").rstrip("\0") != name):
                raise ValueError("partition differs from request")


def create(size, output, definition):
    sectors = size_bytes(size) // SECTOR
    if sectors < 68:
        raise ValueError("image too small for GPT")
    parts = parse_partitions(definition, sectors)
    directory = os.path.dirname(os.path.abspath(output))
    fd, temporary = tempfile.mkstemp(prefix=".gpt-image-", dir=directory)
    try:
        with os.fdopen(fd, "wb") as image:
            image.truncate(sectors * SECTOR)
        command = ["sgdisk", "--clear", "--set-alignment=1"]
        for index, (name, first, last) in enumerate(parts, 1):
            command.extend([f"--new={index}:{first}:{last}",
                            f"--typecode={index}:{TYPES[name]}",
                            f"--change-name={index}:{name}"])
        subprocess.run(command + [temporary], check=True, stdout=subprocess.DEVNULL)
        validate(temporary, sectors, parts)
        os.link(temporary, output)
    finally:
        os.unlink(temporary)


def main(argv):
    if len(argv) != 4:
        raise ValueError("usage: gpt_image.py SIZE OUTPUT 'TYPE:START:SIZE ...'")
    create(*argv[1:])


if __name__ == "__main__":
    try:
        main(sys.argv)
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        print(f"gpt_image: {error}", file=sys.stderr)
        sys.exit(1)