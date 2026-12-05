# LaxFS core

This directory holds the LaxFS filesystem core, as designed in
[DESIGN.md](DESIGN.md). It is portable C with no operating-system calls, so
it can run as a host library, a user-space process, or inside a kernel
adapter (DESIGN.md section 2A).

## What is here (Phase 0 of DESIGN.md section 22)

- `src/crc32c.c`: CRC32C, the checksum for every block and node.
- `src/format.c`: encoders and decoders for the superblock and its 64-slot
  ring, the node header and node checksum, the inode record, the extent
  value, and the log record. Fields are little-endian at explicit offsets.
- `src/alloc.c`: the allocation group's free-space model. Free runs are kept
  in two indexes, by position and by size, and always describe the same
  runs. Allocation is best fit, or first fit after a hint, and a free merges
  with its neighbours.

## Not here yet

- The B-tree nodes, copy-on-write commits, the journal, and recovery (Phase 1).
- Directory, checksum, refcount, quota, and xattr item encoders.
- Inline file data and the superblock writer.
- A simulated block device, a frontend, or any tool (`mkfs`, `fsck`).
- The kernel driver. unlax has no block device, PCI enumeration or DMA yet.

## Testing

    make test                                   # host build, no sanitizers
    make test SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"

`tests/test_alloc.c` runs a random sequence of allocations and frees against a
plain bitmap, checking the allocator's invariants and its choice of run after
every step. `tests/test_format.c` round-trips each structure and checks that
damage, a wrong magic number, a torn log tail and unknown features are all
refused. `tests/test_crc32c.c` checks CRC32C against known answers.
