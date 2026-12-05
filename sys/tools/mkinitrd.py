#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
#
# mkinitrd.py - pack the boot archive read by sys/kern/initrd.c.
#
#   mkinitrd.py OUT KIND:NAME=PATH [KIND:NAME=PATH ...]
#
# KIND is one of: init, userdrv, bolt, driver.  NAME may carry a grant
# list after "@", e.g. uart@io=3f8-3ff (see sys/include/ulx/abi.h).  Entries are written in the
# order given, and that order is the boot order within each kind.

import struct
import sys

MAGIC = b"ULXI"
VERSION = 1

KINDS = {"init": 1, "userdrv": 2, "bolt": 3, "driver": 4}


def pad8(n):
    return (n + 7) & ~7


def pack(entries):
    out = bytearray(MAGIC + struct.pack("<I", VERSION))
    for kind, name, data in entries:
        name_b = name.encode() + b"\0"       # name_len includes the NUL
        out += struct.pack("<III", kind, len(name_b), len(data))
        out += name_b.ljust(pad8(len(name_b)), b"\0")
        out += data.ljust(pad8(len(data)), b"\0")
    return bytes(out)


def main(argv):
    if len(argv) < 3:
        sys.stderr.write(__doc__)
        return 2
    out_path = argv[1]
    entries = []
    for spec in argv[2:]:
        # the name may carry "=" inside a grant list; the path comes last
        head, _, path = spec.rpartition("=")
        kind_s, _, name = head.partition(":")
        if kind_s not in KINDS or not name or not path:
            sys.stderr.write(f"mkinitrd: bad entry '{spec}'\n")
            return 2
        with open(path, "rb") as f:
            entries.append((KINDS[kind_s], name, f.read()))
    with open(out_path, "wb") as f:
        f.write(pack(entries))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
