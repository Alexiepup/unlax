#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""mkdisk.py - write a disk image with a partition table, for testing.

  mkdisk.py gpt OUT SECTORS
      A protective MBR, and a GPT with primary and backup headers and two
      partitions: sectors 2048..3071 (EFI System) and 16384..20479 (data).

  mkdisk.py mbr OUT SECTORS
      An MBR with a primary partition at 2048 (1024 sectors), and an extended
      partition at 8192 (8192 sectors) holding two logical partitions: 10240
      (1024 sectors, number 5) and 14336 (1024 sectors, number 6).

SECTORS is the disk size in 512-byte sectors.  The output is deterministic.
"""
import struct
import sys
import uuid
import zlib

SECTOR = 512
DISK_GUID = uuid.UUID("5a1d6f3e-0c9b-4e27-9d3a-7f2b1c4e8a10")
ESP_TYPE = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
DATA_TYPE = uuid.UUID("0FC63DAF-8483-4772-8E79-3D69D8477DE4")


def mbr_entry(ptype, start, count, boot=False):
    return struct.pack("<B3sB3sII", 0x80 if boot else 0, b"\0\0\0",
                       ptype, b"\0\0\0", start, count)


def mbr_sector(entries):
    sec = bytearray(SECTOR)
    body = b"".join(entries)
    sec[0x1BE:0x1BE + len(body)] = body
    sec[510:512] = b"\x55\xaa"
    return sec


def gpt(total):
    out = bytearray(total * SECTOR)
    partitions = [
        (ESP_TYPE, uuid.UUID(int=1), 2048, 1024, "EFI System"),
        (DATA_TYPE, uuid.UUID(int=2), 16384, 4096, "unlax data"),
    ]

    # Protective MBR: one entry of type 0xEE covering the disk.
    out[0:SECTOR] = mbr_sector([mbr_entry(0xEE, 1, min(total - 1, 0xFFFFFFFF))])

    entries = bytearray(128 * 128)
    for i, (ptype, unique, first, count, name) in enumerate(partitions):
        e = bytearray(128)
        e[0:16] = ptype.bytes_le
        e[16:32] = unique.bytes_le
        struct.pack_into("<QQQ", e, 32, first, first + count - 1, 0)
        e[56:128] = name.encode("utf-16-le").ljust(72, b"\0")
        entries[i * 128:(i + 1) * 128] = e
    entries_crc = zlib.crc32(bytes(entries))
    entries_sectors = len(entries) // SECTOR  # 32
    first_usable = 2 + entries_sectors        # 34
    last_usable = total - 1 - entries_sectors - 1

    def header(me, other, entries_lba):
        h = bytearray(92)
        h[0:8] = b"EFI PART"
        struct.pack_into("<I", h, 8, 0x00010000)     # revision 1.0
        struct.pack_into("<I", h, 12, 92)            # header size
        struct.pack_into("<QQQQ", h, 24, me, other, first_usable, last_usable)
        h[56:72] = DISK_GUID.bytes_le
        struct.pack_into("<QIII", h, 72, entries_lba, 128, 128, entries_crc)
        struct.pack_into("<I", h, 16, zlib.crc32(bytes(h)))
        return bytes(h)

    primary_entries = 2
    backup_entries = total - 1 - entries_sectors
    out[1 * SECTOR:1 * SECTOR + 92] = header(1, total - 1, primary_entries)
    out[primary_entries * SECTOR:primary_entries * SECTOR + len(entries)] = entries
    out[backup_entries * SECTOR:backup_entries * SECTOR + len(entries)] = entries
    out[(total - 1) * SECTOR:(total - 1) * SECTOR + 92] = header(total - 1, 1, backup_entries)
    return out


def mbr(total):
    out = bytearray(total * SECTOR)
    ext_start, ext_count = 8192, 8192

    out[0:SECTOR] = mbr_sector([
        mbr_entry(0x83, 2048, 1024, boot=True),
        mbr_entry(0x05, ext_start, ext_count),
    ])
    # First EBR (at 8192): logical 5 at +2048 relative to this EBR, then a
    # link to the next EBR, relative to the extended partition.
    ebr0 = mbr_sector([
        mbr_entry(0x83, 2048, 1024),
        mbr_entry(0x05, 4096, ext_count - 4096),
    ])
    # Second EBR (at 8192 + 4096 = 12288): logical 6, no further link.
    ebr1 = mbr_sector([mbr_entry(0x83, 2048, 1024)])
    out[ext_start * SECTOR:(ext_start + 1) * SECTOR] = ebr0
    out[(ext_start + 4096) * SECTOR:(ext_start + 4097) * SECTOR] = ebr1
    return out


def main(argv):
    if len(argv) != 4 or argv[1] not in ("gpt", "mbr"):
        sys.stderr.write(__doc__)
        return 2
    total = int(argv[3])
    image = gpt(total) if argv[1] == "gpt" else mbr(total)
    with open(argv[2], "wb") as f:
        f.write(image)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
