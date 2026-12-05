# LaxFS core

This directory holds the LaxFS filesystem, as designed in
[DESIGN.md](DESIGN.md). The core is portable C with no operating-system calls,
so it runs as a host library and inside the kernel, which links it through the
volume glue in `sys/kern/volume.c`. Host-only code lives in `host/`.

## What is here

Core (`src/`, `include/laxfs/`):

- `crc32c.c`: CRC32C, the checksum for every block and node.
- `format.c`: encoders and decoders for the superblock and its ring, the node
  header and node checksum, the inode record, the extent value and the log
  record. Fields are little-endian at explicit offsets.
- `tree.c`: B-tree nodes (fixed slots, packed values) and a read cursor that
  checks every node's CRC, level and address before using it.
- `fs.c`: read-only volumes. Mount picks the valid superblock slot with the
  highest generation. Then stat, lookup, path resolution, directory listing
  and file reads all go through the cursor.
- `alloc.c`: the allocation group's free-space model, with two indexes that
  always describe the same runs. It is host-tested and not yet used by any
  writer.

Host (`host/`):

- `tree_build.c`: builds a tree bottom-up from sorted items.
- `mkfs.c` and `laxfs_mkfs.c`: write a volume from a directory. `make tools`
  builds `build/laxfs-mkfs`, used as `laxfs-mkfs SRCDIR IMAGE [LABEL]`.

## Version 0

What is written and read now is version 0, a read-only layout built in one
pass. `include/laxfs/fs.h` lists the places where it differs from DESIGN.md.

## Not here yet

- Writes: copy-on-write commits, the journal, recovery, and the allocator's
  use in a writer (DESIGN.md Phase 1).
- Checksum, refcount, quota and xattr trees, and inline data.
- Symbolic links (mkfs copies their targets), holes, and `..` lookups.
- A checker (`fsck`) and a dump tool.

## Building and testing

    make test                                   # host tests
    make test SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
    make tools                                  # build/laxfs-mkfs

The top-level `make` builds the core into the kernel with the freestanding
flags, and `make check` boots a volume built from `examples/laxfs/root`.

The tests:

- `test_alloc.c`: random allocations and frees against a plain bitmap, checking
  the allocator's invariants and its choice of run after every step.
- `test_format.c`: round trips for each structure, and refusal of damage, wrong
  magic numbers, torn log tails and unknown features.
- `test_crc32c.c`: CRC32C against known answers.
- `test_tree.c`: a 20,000-item tree, with exact lookups, seeks, a full ordered
  walk, an empty tree, an oversized value, a flipped byte and a node read from
  the wrong address.
- `test_fs.c`: builds a volume from a directory, including a 130 MiB file that
  crosses an extent boundary, and reads it back through a file descriptor,
  with a damaged superblock refused.
