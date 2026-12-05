# LaxFS: A UNIX Filesystem Designed Around NVMe

Status: draft 1. Phase 0 is implemented, and a read-only version 0 of the Phase 1 read path works, with its differences from this design listed in `include/laxfs/fs.h`. Writes, the journal and recovery are not built yet. See `README.md`.
Scope: an on-disk format, the in-memory architecture, the I/O engine, the POSIX semantics, and the plan to build it.

---

## 0. Summary

LaxFS is a copy-on-write (CoW), extent-based, checksummed filesystem with full POSIX file semantics. It is built for NVMe solid-state drives rather than adapted to them. Five decisions drive the rest of the design:

1. **No in-place overwrite of metadata or of checksummed data by default.** NAND flash cannot overwrite a page; the drive's Flash Translation Layer (FTL) already remaps every write. LaxFS writes new copies and switches pointers atomically, which keeps the FTL's work sequential and makes crash recovery simple. The one exception is files that opt in to `NODATACOW` (§10.4) for database-style in-place updates.
2. **Parallel, per-CPU I/O.** NVMe offers up to 65,535 I/O queue pairs, each up to 65,536 entries deep. LaxFS gives each CPU its own allocation stream, journal lane, and submission queue, so no lock sits on the hot path.
3. **Every write is sized to the drive.** Data is allocated in multiples of the namespace's optimal write size. Metadata nodes are 16 KiB to match flash page size. Free space is returned to the drive with Deallocate only after the freeing transaction is durable.
4. **Zoned Namespaces (ZNS) are a first-class mode.** On a zoned namespace, one LaxFS segment equals one zone and all writes use Zone Append. The same on-disk trees work in both modes; only the allocator and cleaner differ.
5. **The core is kernel-independent.** The format and the filesystem core call no operating-system service. They reach storage, memory, threads, time, caching, and diagnostics only through six ports (§2A). A kernel, a user-space process, or a test harness can supply those ports, so the same core runs everywhere.

LaxFS's core (CoW B-trees, checksums, snapshots, reflinks) follows the same family of ideas as Btrfs. The NVMe-specific parts (queue-per-CPU journal lanes, optimal-write-size allocation, TRIM-after-checkpoint, ZNS mode, atomic-write-based torn-write protection, device offload) are where LaxFS departs from it.

---

## 1. Goals and Non-Goals

### 1.1 Goals

- **G1 POSIX semantics.** Regular files, directories, symlinks, hard links, FIFOs, sockets, character and block devices, `stat` with nanosecond timestamps, `rename` atomicity, `O_DIRECT`, `mmap`, `fsync`/`fdatasync`, sparse files (holes), `fallocate` with punch-hole, extended attributes, POSIX ACLs, `flock`/`fcntl` locks (provided by the frontend), and the standard quota model.
- **G2 Throughput.** Sequential read and write within 90% of the drive's rated sustained bandwidth on a single namespace, for 128 KiB and larger requests.
- **G3 Latency.** 4 KiB random read with polled completions adds under 5 µs of host overhead on top of device latency. `fsync` latency is at most about 2× the device's single-write latency, under group commit.
- **G4 Parallelism.** Throughput scales with the number of submitting CPUs until the drive's bandwidth or IOPS limit is reached. No global lock on read, write, or fsync paths.
- **G5 Write efficiency.** Write amplification (device bytes written ÷ application bytes written) stays at or below 1.3 at 70% space utilization with hot/cold separation on, as a target to measure against.
- **G6 Integrity.** Every data and metadata block is checksummed. Torn writes and bit rot are detected, and mirrored or duplicated copies repair them when they exist.
- **G7 Crash consistency.** After any power loss, the filesystem mounts to the last durable checkpoint plus every journal record that completed with its FUA flag set. Mount time is bounded by journal size, not by volume size.
- **G8 Drive longevity.** The filesystem spreads writes evenly across erase blocks and reports device wear through standard NVMe telemetry.

### 1.2 Non-Goals

- Not a cluster or network filesystem.
- Not a replacement for a block-level RAID stack beyond simple mirroring and striping across namespaces (see §15.5).
- No support for 512-byte logical blocks on the data path. A drive that offers only 512-byte formats must be reformatted to 4 KiB logical blocks, or accessed through an emulation layer that is outside this design.
- No automatic deduplication in the first release. Reflinks cover explicit sharing.

---

## 2. Design Principles

| # | Principle | Why it matters on NVMe |
|---|-----------|------------------------|
| P1 | Never overwrite in place | NAND cannot rewrite a page without erasing its block. Every in-place update costs the FTL a read-modify-write and erase cycle. |
| P2 | Write large, aligned units | The drive reports optimal write sizes. Aligned writes avoid read-modify-write in the FTL and keep the write cache coalesced. |
| P3 | Separate hot and cold data | Data that dies together should sit in the same erase block. Mixed lifetimes force the FTL to copy live data during its own garbage collection. |
| P4 | Tell the drive what is dead | After a free becomes durable, send Deallocate (TRIM). Without it, the FTL keeps dead pages alive and copies them later. |
| P5 | Submit in parallel, complete by polling | NVMe queues are cheap. One queue per CPU with polled completions removes interrupt latency and lock contention. |
| P6 | Flush only where ordering matters | A volatile write cache makes FLUSH expensive. Use FUA on the journal, and one FLUSH before each checkpoint, not one per write. |
| P7 | Let the drive do the work it can | Use Write Zeroes, Verify, Simple Copy, and Compare-and-Write where the controller supports them. |
| P8 | Respect power and thermal limits | Background work (cleaning, scrubbing, discard, snapshot deletion) is rate-limited and paused under thermal throttling or high foreground latency. |
| P9 | Read the drive's own report card | Use the SMART/Health log and Error log to drive scrubbing, to throttle, and to warn before failure. |

---

## 2A. Portability Architecture

LaxFS is kernel-independent. The on-disk format and the filesystem core (trees, allocator, journal, checkpoints, recovery, cleaner, and integrity checks) call no operating-system service and assume no kernel, driver, or system library. They reach the outside world only through the ports in §2A.2. An operating system, a user-space process, or a test harness supplies each port.

### 2A.1 Layers

```
Frontend adapter   POSIX-style operations (lookup, create, read, write, fsync, rename, xattr, ...)
       |
LaxFS core         trees, copy-on-write, allocator, journal, checkpoint, recovery, cleaner, scrub, checksums
       |
Ports              Block | Memory | Concurrency | Time | Data cache | Diagnostics
       |
Platform           kernel, user-space NVMe driver, simulated device, test rig
```

The frontend adapter is the only layer that knows the host's file interface. The core knows only the ports.

### 2A.2 The six ports

**Block port (device I/O).** The core's only path to storage.
- Identify the controller and namespace; read log pages.
- Submit the NVMe commands the design uses: Read, Write, Flush, Dataset Management (Deallocate), Write Zeroes, Verify, Copy, Compare-and-Write, Zone Append, and Zone Management Send and Receive. Each one is optional; the port reports which exist.
- Submit asynchronously and in batches. Completion is either polled (the core calls `poll`) or delivered through a callback. The port declares which.
- Set FUA per write and issue FLUSH on request.
- Register buffers when it can, so the core can reuse DMA mappings.
- Reset the controller after a fatal error.
- Implementations include: the host kernel's block path, a user-space NVMe driver that maps the controller's registers and queues itself, a file or memory image, and a simulator used for testing (§21.2).

**Memory port.** Aligned allocation (4 KiB minimum, larger on request), DMA-capable buffers with physical or IOMMU-mapped addresses when the platform needs them, and pinning for outstanding I/O. The core never frees a buffer while an I/O is using it.

**Concurrency port.** Execution-context identifiers (a CPU index, or a stable per-thread slot when CPU identity is unavailable), mutexes, read-write locks, atomic integers, and per-context storage. The core takes no lock the port does not provide.

**Time port.** Monotonic time in nanoseconds for timers and throttles, and wall-clock time in seconds and nanoseconds for file timestamps.

**Data cache port.** File data caching and writeback. Two implementations:
- *Core cache:* a simple cache inside LaxFS, used by the library and user-space frontends.
- *Host cache:* the operating system's own page cache, used by an OS adapter. The core tells it which pages are dirty, asks it to write pages back, and waits for completion.

Both must support dirty tracking per file, ordered writeback, and invalidation after a truncate or punch-hole.

**Diagnostics port.** Leveled log messages, counters, and alerts to an administrator (for example, a critical SMART warning). The core never writes to standard output or to a system log directly.

### 2A.3 Rules every port must meet

1. **Completion means the device has it.** A write with FUA that completes is on durable media. Without FUA, completion promises nothing about ordering; the core issues FLUSH before it depends on ordering (§7.3).
2. **No ordering is assumed between independent requests.** The core waits on completions where order matters (§7.2, §8.4).
3. **Monotonic time never goes backward.**
4. **DMA memory stays valid until its I/O completes.**
5. **Errors are reported, not hidden.** A failed command returns a status the core can record. A timeout is reported as a timeout.

### 2A.4 What is kernel-independent and what is port-specific

| Part | Where it lives | Port-dependent? |
|------|----------------|-----------------|
| On-disk format, all trees and records | Core | No |
| Copy-on-write, checkpoints, recovery | Core | No |
| Journal lanes and group commit | Core; lane-to-context mapping through the concurrency port | Mapping only |
| Allocator, streams, cleaner | Core | No |
| Checksums (CRC32C) | Core; uses CPU instructions when present, table-based otherwise | No |
| NVMe command set and queue use | Block port | Yes |
| Polling vs. callbacks | Block port declares; core adapts | Yes |
| Page cache and `mmap` | Data cache port and frontend | Yes |
| POSIX semantics | Frontend adapter (mapping); the behavior is the same everywhere | Mapping only |
| Locks (`flock`, `fcntl`) | Frontend; the core provides nothing | Yes |
| Tools (`mkfs`, `fsck`, `laxfs-dump`) | User space; use the block port, so they also run on image files | No |

### 2A.5 Consequences

- The first working system needs no kernel. The library, the simulated device, and a user-space frontend are enough to reach Phase 1 (§22).
- A kernel adapter is an add-on. It maps the frontend's operations to the host's file interface and the host's page cache to the data cache port. The core does not change.
- Porting to a new operating system means writing a block port, a memory port, a concurrency port, a time port, a data cache port (or using the core cache), and a frontend adapter. The format does not change.

---

## 3. Device Model: What LaxFS Reads From the Drive

At mount (or `mkfs`), LaxFS issues NVMe Identify and Get Log Page commands and derives its geometry from the results. Nothing is hard-coded to one drive model.

### 3.1 Identify Namespace fields used

| Field | Used for |
|-------|----------|
| `FLBAS` / LBA format table | Select a 4096-byte LBA format. Refuse to format on 512-byte-only formats unless `--allow-512` is given. |
| `NPWG`, `NPWA` | Preferred write granularity and alignment. Sets the minimum write size (never below 4 KiB). |
| `NOWS` | Optimal write size. Default allocation run size when reported; otherwise 128 KiB. |
| `NPDG`, `NPDA` | Preferred deallocate granularity and alignment. Discard requests are rounded to this. |
| `NOIOB` | Optimal I/O boundary. The allocator avoids splitting a single I/O across it. |
| `AWUN`, `AWUPF` | Atomic write unit (normal and power-fail). Blocks no larger than AWUPF are torn-write safe. |
| `DLFEAT` | Deallocated/unwritten read behavior. If deallocated blocks read as zeros, LaxFS can skip zeroing new allocations. |
| `DPS` | End-to-end protection information type. If set, LaxFS uses PI for the metadata checksum path (§10.6). |
| `NSZE`, `NCAP` | Namespace size and capacity. Drives the layout in §5. |

### 3.2 Identify Controller fields used

| Field | Used for |
|-------|----------|
| `MDTS` | Maximum transfer size. Caps a single request. |
| `NN` | Number of namespaces. Used for multi-namespace layout (§15.5). |
| `SQES`, `CQES` | Submission and completion entry sizes. Verified, not assumed. |
| `VWC` | Volatile write cache present. If clear, FLUSH is a no-op and is skipped. |
| `ONCS` | Optional NVM commands supported: Write Zeroes, Dataset Management, Verify, Compare, Copy (Simple Copy). |
| `WCTEMP`, `CCTEMP` | Warning and critical temperature thresholds for throttling (§17). |

### 3.3 Zoned Namespace fields (when the namespace is zoned)

| Field | Used for |
|-------|----------|
| Zone size, zone capacity | One LaxFS segment = one zone. Writable capacity may be smaller than zone size; the allocator respects capacity. |
| `MAR`, `MOR` | Maximum active and open resources. Sets how many streams the allocator may hold open (§6.4). |
| Zone state, write pointer (Report Zones) | Used at mount to rebuild per-zone state. Zones are never assumed clean without a report. |

### 3.4 Log pages used

| Log page | Used for |
|----------|----------|
| SMART/Health (0x02) | Temperature, percentage used, available spare, media errors, data units written and read (for write amplification). |
| Error information (0x01) | Recent command errors, correlated with filesystem I/O errors in the log. |

---

## 4. Operating Modes

LaxFS supports two modes, selected at `mkfs` time and recorded in the superblock. The on-disk trees are identical; the allocator and cleaner differ.

### 4.1 Conventional mode (default)

- Any namespace that is not zoned.
- Space is managed in 2 MiB **segments** (allocation units). Within a segment, blocks are allocated by bitmap.
- Free space is returned through a CoW-safe discard pipeline (§11.4).
- Cleaning is limited to defragmenting segments that have become sparse (§12.2).

### 4.2 Zoned mode

- Zoned Namespace (ZNS) with sequential-write-required zones.
- One **segment** is one zone. Writes use Zone Append; the drive returns the LBA it wrote to.
- Garbage collection is mandatory and runs as a log cleaner (§12.1).
- Zone reset replaces discard.

A drive that is zoned but has a small conventional area can keep the superblock ring and journal there. Where no conventional area exists, the journal and superblock ring use two dedicated zones in ping-pong append mode (§6.5).

---

## 5. On-Disk Layout

All offsets are byte offsets from the start of the namespace. All multi-byte integers are little-endian. Everything is aligned to at least 4 KiB and, when possible, to the segment size.

```
Offset             Size            Region
-----------------  --------------  ------------------------------------------------
0                  1 MiB           Reserved: partition table and any boot code (for example, GPT)
1 MiB              256 KiB         Superblock ring (64 slots x 4 KiB)
1 MiB + 256 KiB    up to 2 MiB     Reserved for future use (zeroed)
2 MiB              256 MiB         Journal: 8 lanes x 32 MiB (§8)
258 MiB            (rest)          Allocation groups AG0 ... AGn-1 (§5.2)
(end - 1 MiB)      1 MiB           Backup superblock copy, geometry record, backup partition table
```

The reserved areas leave room for a partition table and any boot code without touching LaxFS structures.

### 5.1 Superblock ring

The superblock is not a single fixed sector. It is a ring of 64 slots of 4 KiB each. Each commit writes the next slot in the ring, so no single erase block takes every superblock update. This spreads wear and keeps a history of the last 64 checkpoints.

- A slot is valid if its CRC32C matches and its magic is correct.
- At mount, LaxFS scans the ring and takes the valid slot with the highest generation.
- Zoned mode: the ring is replaced by an append-only checkpoint zone. Each checkpoint appends one slot. When the zone fills, the other zone of the ping-pong pair takes over and the full one is reset after its successor is durable.

### 5.2 Allocation groups (AGs)

- Default AG size: 1 GiB (512 segments of 2 MiB). In zoned mode, one AG is a fixed number of zones (default: 1 GiB worth of zones, rounded up to whole zones).
- Each AG has its own lock, its own free-space bitmap, and its own by-size index. There is no volume-wide allocation lock.
- Each AG starts with an AG header block: AG generation, free-block count, largest free extent, and a CRC32C.
- AG count is chosen at `mkfs` from namespace size: `clamp(size / 1 GiB, 4, 4096)`.

### 5.3 Segment bitmaps

Each 2 MiB segment has a 512-bit (64-byte) allocation bitmap, one bit per 4 KiB block. The bitmaps live in the AG's free-space tree (§6.3), so one 16 KiB node covers 256 segments, which is 512 MiB of space.

---

## 6. Core On-Disk Structures

### 6.1 Common node format (16 KiB)

Every tree node is 16 KiB, which matches the page size of many current NAND generations and gives a B-tree fan-out of several hundred keys per node.

```
struct laxfs_node_hdr {         /* 96 bytes at the start of every node */
    u32 magic;                  /* 0x4C4E4F44 ("LNOD") */
    u32 crc32c;                 /* over the node, excluding this field */
    u64 generation;             /* transaction generation that wrote it */
    u64 logical_addr;           /* byte offset where this node lives */
    u64 tree_id;                /* which tree owns it */
    u64 owner_ino;              /* for per-inode trees; 0 otherwise */
    u16 level;                  /* 0 = leaf */
    u16 nritems;
    u16 flags;                  /* dirty, shared, compressed */
    u8  fsid[16];               /* must match superblock */
    u8  reserved[...];
};
```

Items inside a node are fixed-width keys with variable-length values packed from the end of the node. A node's CRC32C is verified on every read.

### 6.2 Superblock

```
struct laxfs_super {
    u64 magic;                  /* "LAXFS\x01\0\0" */
    u32 version_major, version_minor;
    u8  uuid[16];
    u8  label[64];
    u64 generation;             /* checkpoint generation */
    u64 total_blocks;           /* 4 KiB blocks */
    u32 block_shift;            /* 12 */
    u32 node_shift;             /* 14 (16 KiB) */
    u32 segment_shift;          /* 21 (2 MiB) or zone size in zoned mode */
    u32 ag_count;
    u32 mode;                   /* CONVENTIONAL or ZONED */
    u64 feat_compat, feat_ro_compat, feat_incompat;
    u64 root_tree_addr;         /* root of the tree of trees */
    u64 journal_start, journal_len;
    u64 journal_head_seq;      /* first record not yet checkpointed */
    u64 free_pending_addr;      /* see §11.4 */
    u32 csum_type;              /* 0 = CRC32C */
    u32 pi_type;                /* protection information type, if used */
    u8  reserved[...];
    u32 crc32c;                 /* last field */
};
```

`feat_compat` features may be ignored by older code. `feat_ro_compat` features require read-only mount if unknown. `feat_incompat` features refuse to mount if unknown.

### 6.3 Trees

LaxFS has one **tree of trees** (the root tree). Each entry in it is the root address of another tree:

| Tree | Key | Value | Purpose |
|------|-----|-------|---------|
| Root tree | `(tree_id)` | root node address, generation | Locates all other trees |
| Subvolume tree (per subvolume) | `(ino)` | inode item | The namespace of one subvolume |
| Inode items | `(ino, INODE)` | inode record (§6.4) | Stat data and small inline data |
| Directory index | `(dir_ino, DIR_ITEM, hash(name))` | child ino, type, name | Directory lookup and readdir |
| Extent tree | `(ino, EXTENT, file_offset)` | physical block, length, flags | File-to-disk mapping |
| Checksum tree | `(phys_block, CSUM)` | CRC32C for each 4 KiB block | Data integrity; sequential scan order |
| Free-space tree (per AG) | `(start_block)` and `(length, start_block)` | free runs | Allocation (by position and by size) |
| Refcount tree | `(phys_block)` | reference count | Reflinks and snapshots |
| Quota tree | `(quota_type, id)` | used bytes, used inodes, limits | uid, gid, and project quotas |
| Xattr tree (per inode) | `(ino, XATTR, name_hash)` | name, value | Extended attributes and ACLs |

Sharing one B-tree implementation across all of these keeps the code small and the checksum and CoW rules uniform.

### 6.4 Inode record

Fixed 256-byte record plus optional inline data, stored as one item in the subvolume's inode tree.

```
struct laxfs_inode {
    u64 ino;
    u32 mode;                   /* S_IF* | permission bits */
    u32 uid, gid;
    u32 nlink;
    u32 flags;                  /* APPEND, IMMUTABLE, NODATACOW, COMPRESS, ENCRYPT, INLINE */
    u64 size;                   /* bytes */
    u64 blocks;                 /* 4 KiB blocks allocated */
    u64 atime_s, mtime_s, ctime_s, btime_s;   /* seconds */
    u32 atime_ns, mtime_ns, ctime_ns, btime_ns; /* nanoseconds */
    u64 generation;             /* export generation for stable file handles, bumped on reuse */
    u32 project_id;
    u32 rdev;                   /* device number, for char/block devices */
    u64 xattr_root;             /* 0 if no xattrs */
    u64 extent_root;            /* 0 for inline or empty files */
    u8  csum_type, compress_type, enc_type;
    u8  reserved[...];          /* padding to 256 bytes */
    /* followed by up to 3 KiB of inline data when INLINE is set */
};
```

Inline data holds files up to about 3 KiB. Small files and fast symlinks therefore cost no extent tree and no extra block.

### 6.5 Directories

- Directory entries are keyed by `hash(name)` using SipHash-2-4 with a per-filesystem random key. The keyed hash prevents hash-flooding attacks.
- Readdir cookies are the hash value. Hash order is stable under insertions and deletions, so a reader that holds a cookie across concurrent changes sees each surviving entry once.
- Full 64-bit hash collisions are kept under the same key, ordered by name, so lookups stay exact.
- `.` and `..` are not stored; they are implied by the inode and the parent pointer in the inode.
- Maximum name length is 255 bytes (POSIX `NAME_MAX`). Maximum path length is 4096 bytes (`PATH_MAX`).

### 6.6 Extents and checksums

- An extent maps a range of a file, starting at a 4 KiB-aligned byte offset, to a run of physical blocks. Length is in blocks; the maximum extent length is 128 MiB, which limits the cost of rewriting a large extent.
- Extent flags: `UNWRITTEN` (preallocated, reads as zero), `COMPRESSED`, `SHARED` (reflink; refcount tree has details), `HOLE`.
- Checksums are kept separately in the checksum tree, keyed by physical block. This lets a scrub walk the checksum tree in physical order and issue large sequential reads.
- CRC32C is the default. Implementations use the CPU's CRC32C instructions where present (x86 SSE4.2, ARMv8 CRC) and a portable table-based routine otherwise, so checksum cost is a small fraction of the I/O cost on any CPU.

### 6.7 Free-space tree

Each AG keeps two B-trees:

- **By position:** key `(start)`, value `(length)`. Used to find free space near a hint (for example, next to the file's last extent).
- **By size:** key `(length, start)`. Used for best-fit allocation of large runs.

Both trees always describe the same free runs. Every allocation or free updates both inside one transaction.

---

## 7. Consistency: Copy-on-Write and Checkpoints

### 7.1 Two kinds of durability

- **Checkpoint:** a full, consistent snapshot of all trees, committed by writing a new superblock slot. Costs a full tree flush, so it runs periodically.
- **Log record:** a small redo record for one operation (an inode change, an extent map change, a directory update). Written sequentially to a journal lane. Makes one `fsync` cheap without a full checkpoint.

### 7.2 Write ordering rule

> A pointer to a block may only be written to durable metadata after the block's data is durable on the device.

With CoW, no pointer ever points at a block that does not yet contain its data, provided the data write completes before the metadata that references it is written. LaxFS enforces this by waiting on data completions before issuing the metadata write (or the log record that refers to it).

### 7.3 Checkpoint commit

1. Freeze the current transaction generation `G`. New operations go into `G+1`.
2. Flush all dirty data for generation `G` (writeback, all AGs, in parallel).
3. Write all dirty tree nodes for generation `G` to newly allocated space, bottom up. Each parent is written after its children complete.
4. Issue a FLUSH if the drive reports a volatile write cache (`VWC` set).
5. Write the new superblock slot (`generation = G`, new root tree address) with FUA.
6. Once the superblock is durable, advance `journal_head_seq`, release journal space, and move space freed in generation `G-1` from pending to discardable (§11.4).

The superblock write in step 5 is the single commit point. A crash before it leaves the previous slot intact. A crash after it leaves the new one.

### 7.4 Recovery

1. Scan the superblock ring and pick the valid slot with the highest generation.
2. Mount to that checkpoint's root tree. Nothing older is read.
3. Scan each journal lane from its `journal_head_seq` forward. Each record carries a sequence number, a CRC32C, and the generation it belongs to.
4. Replay records in sequence order. Stop each lane at the first record with a bad CRC, a sequence gap, or a generation older than the checkpoint. That record and everything after it is a torn tail and is discarded.
5. Replayed records mark dirty nodes in memory. The next checkpoint writes them.
6. Rebuild in-memory counters (free space summary, quota usage) from the trees. Verify them against the journal only if the `RECOVERY_VERIFY` mount option is set.

Mount time is bounded by the journal size (at most 256 MiB, §8), because checkpoints run often enough to keep the journal short. On a typical NVMe drive this is well under a second.

---

## 8. Journal: Per-CPU Log Lanes

### 8.1 Layout

- The journal is 256 MiB at a fixed offset, split into **8 lanes of 32 MiB** each.
- Each lane is a ring of 4 KiB-aligned log blocks. Records never straddle a lane boundary.
- Lane selection: `lane = cpu_id mod lane_count`. Each lane is written by a small set of CPUs. Lanes are the reason fsync does not serialize.
- The lane count is set at `mkfs` (power of two, 1 to 16). Larger counts suit machines with many CPUs and deep NVMe queues.

### 8.2 Record format

```
struct laxfs_log_rec {
    u32 magic;                  /* "LLOG" */
    u32 crc32c;                 /* over the record */
    u64 seq;                    /* monotonic per lane, global order via global seq */
    u64 generation;
    u32 type;                   /* INODE, EXTENT_ADD, EXTENT_DEL, DIR_ADD, DIR_DEL, XATTR, QUOTA, COMMIT */
    u32 len;
    /* payload follows, padded to 4 KiB when it ends a group */
};
```

### 8.3 Group commit

- An `fsync` on lane `L` appends its records and waits for a **COMMIT** record with FUA.
- Concurrent `fsync` calls on the same lane are batched. The first caller issues the write; later callers that arrive before the write completes share it.
- The batching window is zero when the lane is idle, so a single synchronous writer gets the lowest latency. Under concurrency, the window closes when the write is issued, which avoids a timer.

### 8.4 Data before log

An `fsync` first waits for the data it covers to complete (step 2 of §7.3, restricted to that file). Only then does the log record that points to it get written. Data is never referenced by a durable log record before it is durable.

### 8.5 Journal versus checkpoint

The checkpoint timer is 30 seconds. A checkpoint also runs early when:

- a lane is more than 75% full, or
- dirty metadata exceeds 256 MiB, or
- the drive reports a critical SMART warning and the controller should be quiesced.

---

## 9. Allocation

### 9.1 Principles

- Allocation is always from free space. CoW guarantees that no allocated block is overwritten in place.
- Allocations are made in units of at least **one optimal write unit** (NOWS, or 128 KiB if not reported), up to 2 MiB per request, so each allocated run is one large, aligned write.
- Allocation is per CPU and per AG. A thread chooses its AG from its CPU, then falls back to the AG with the most free space.

### 9.2 Delayed allocation

Writes land in the file data cache (§13). Blocks are not allocated until writeback. This lets the allocator see the whole dirty range and place it in one large extent. A file written sequentially in 4 KiB calls ends up as a few large extents rather than thousands of small ones.

### 9.3 Streams (hot and cold)

The allocator keeps one open **stream** per temperature per CPU group. The default streams:

| Stream | Contents | Notes |
|--------|----------|-------|
| META | Tree nodes, journal checkpoints | Small writes, but grouped; highest update rate |
| HOT_DATA | Recently written file data, small files, directory data | Likely to be overwritten or deleted soon |
| COLD_DATA | Data that has survived a cleaning pass or been written once and not touched | Long-lived |
| GC | Live data moved by the cleaner | Kept apart so cleaner output does not mix with new writes |

Streams are the main lever for write amplification. Data with similar lifetimes lands in the same segments, so segments empty out completely and can be discarded or reset without copying.

### 9.4 Stream limits in zoned mode

- The number of open zones is capped at `min(MAR, MOR, 8)`. Each stream holds one open zone.
- A zone is **finished** (Zone Finish) when it is nearly full, to release the active-resource slot early.

### 9.5 Free-space reservation

- A default 5% of blocks is reserved for root (matches the POSIX convention of reserved blocks).
- A separate **cleaner reserve** of 2% is kept free for the cleaner. Without it, a full filesystem cannot clean itself.
- At 90% utilization, LaxFS switches to more aggressive cleaning and raises a diagnostics alert (§2A.2).

---

## 10. Data Path

### 10.1 Read path

1. Look up the inode in the inode cache. Check permissions.
2. Look up the extent covering the requested offset in the extent tree. Cache the extent in the per-file extent cache.
3. Coalesce adjacent extents into one NVMe read up to 1 MiB (or the NOIOB boundary, whichever is smaller).
4. Submit reads through the CPU's queue pair (§11.1). Use scatter-gather descriptors that point straight at the data cache's pages, so no bounce copy is made.
5. On completion, verify CRC32C against the checksum tree. On mismatch, try the mirror (§15.5). If no good copy exists, return `EIO` and record the error.

**Readahead.** Sequential detection starts readahead at 128 KiB and doubles it up to 4 MiB per stream. Random access turns readahead off. Readahead I/O is submitted at a lower priority than foreground reads.

**Unwritten extents** (preallocated, never written) return zeros without any device read.

### 10.2 Write path (buffered)

1. The frontend's `write` copies into the data cache and marks pages dirty. No device I/O occurs.
2. Writeback (per inode, in parallel across AGs) allocates a run from the stream for HOT_DATA (or COLD_DATA if the file is marked cold).
3. Compute CRC32C for each 4 KiB block. Store checksums in the checksum tree update for this generation.
4. Submit the data writes in aligned, maximal-size requests.
5. On completion, update the extent tree in memory and mark the affected nodes dirty for the next checkpoint or log record.

### 10.3 Direct I/O

Direct I/O (exposed as `O_DIRECT` on hosts that have it) bypasses the data cache. Writes still go to new space (CoW) unless the file is `NODATACOW`. Reads go straight from the caller's buffers into scatter-gather descriptors where alignment and the memory port allow, with a bounce buffer otherwise.

### 10.4 NODATACOW files

For databases and VM images that need in-place overwrite:

- The file is flagged `NODATACOW` at creation. Overwrites reuse their blocks.
- Checksums are still kept, but a torn overwrite is detected at read time, not prevented.
- Torn-write protection comes from the drive: writes of up to AWUPF bytes are atomic on power loss. When AWUPF is reported, NODATACOW overwrites are aligned to it (commonly 4 KiB to 16 KiB), so one overwrite is one atomic write and no double-write is needed.
- Snapshots and reflinks of `NODATACOW` files copy on write for the first overwrite after the share, as in Btrfs.

### 10.5 Compression (optional, per file or per subvolume)

- Compression unit: 128 KiB of logical data, compressed independently with LZ4 (default) or zstd.
- A compressed unit is stored only if it saves at least one 4 KiB block (ratio better than 1.0 by block count). Otherwise it is stored raw.
- Compression is skipped for files flagged as already compressed (media, archives), detected by a sampling heuristic on the first unit.
- Compression reduces bytes written, which helps write amplification and drive endurance, at the cost of CPU. The default is off.

### 10.6 Checksums and protection information

- Default: CRC32C in the checksum tree, verified on every read.
- If the namespace is formatted with end-to-end protection information (`DPS` set), LaxFS writes PI with each block and verifies it on read. The PI and the in-tree CRC32C are both checked. This catches corruption between the controller and the host.
- Metadata nodes always carry their own CRC32C in the header, regardless of PI.

### 10.7 Encryption (optional, per file or per subvolume)

- Per-file keys, derived from a volume master key with a per-file nonce.
- Contents: AES-256-XTS, with the tweak set to the logical block number so identical blocks at different positions do not match.
- File names: AES-CTS, keyed per directory.
- Checksums are computed over ciphertext, so scrub works without the key.

---

## 11. NVMe I/O Engine

### 11.1 Queues and affinity

- One submission queue and one completion queue per execution context (normally per CPU), mapped by the block port to the controller's I/O queue pairs. If the controller has fewer queue pairs than contexts, contexts share queues in groups of nearby cores (same memory node first, when the platform reports topology).
- Each I/O queue is sized to 1024 entries by default (configurable up to the controller's `MQES`).
- Completion queues used by the read path are polled, not interrupt-driven, when the block port supports polling. Without polling, the core uses completion callbacks. Background work (scrub, cleaner, discard) always uses callbacks.

### 11.2 Submission

- Foreground reads and writes are submitted through the block port's batched asynchronous interface, using buffers the port has registered where it supports that, to avoid per-I/O setup cost.
- The journal and the superblock path issue raw NVMe commands through the block port, so the FUA bit, Zone Append, and Flush are set exactly as the design requires and the port does not reorder or merge them.
- Batch submissions: up to 64 commands per submit call in steady state, where the port supports batching.

### 11.3 Queue depth and request size

- Target queue depth per queue: 32 to 128 for reads, enough to saturate the drive.
- Request size: at least 128 KiB and aligned to NOWS for writes. Reads up to 1 MiB or NOIOB, whichever is smaller.
- Requests never exceed MDTS.
- Buffers are 4 KiB aligned and come from a pool supplied by the memory port. Large pools are preferred, so DMA mappings are few and large.

### 11.4 Discard and TRIM discipline

This is the rule that does the most for flash endurance:

> A block freed in generation `G` is **not** discarded until the checkpoint for generation `G+1` is durable.

Until that point, the old copy is the only copy recovery could need. Discarding it earlier could leave a crash with no valid data.

- Freed runs move through three lists per AG: `pending` (waiting for the next checkpoint), `discardable` (checkpoint durable), and `free` (discarded or never needed it).
- Discard requests are batched. Each Dataset Management command carries up to 256 ranges, each aligned to NPDG and at least 1 MiB where possible.
- Discard runs as a background task, rate-limited (§17.2). It is cheap for the host but can cost the drive time, so it is never on the foreground path.
- On drives that report deallocated blocks read as zero (`DLFEAT`), discarded blocks are not zeroed again when reused.

### 11.5 Flush policy

| Operation | Flush or FUA |
|-----------|--------------|
| Data writes | None |
| Journal commit record | FUA on the record |
| Checkpoint | One FLUSH, then superblock with FUA |
| Discard | None (discard is not a durability operation) |

On a drive with no volatile write cache (`VWC` clear), FLUSH is skipped entirely.

### 11.6 Device offload

Where the controller reports support in Identify Controller `ONCS`:

- **Write Zeroes:** used to zero new allocations that must read as zero, instead of writing zeros over the bus.
- **Verify:** used by the background scrub for a fast media-level check of allocated ranges without transferring data. Host-side CRC32C checks still run on a sample.
- **Simple Copy:** used by the cleaner in conventional mode to move live blocks within the drive, without sending them over PCIe. The host gives source ranges and one destination range; the drive copies them.
- **Compare-and-Write (fused):** available for single-block updates that must change only if the block still holds the expected contents (for example, an AG header's free-block count). Used only when the controller reports the fused operation.

If none of these are reported, LaxFS uses the standard Read, Write, and Deallocate commands with no loss of correctness.

---

## 12. Cleaning and Defragmentation

### 12.1 Zoned mode: log cleaner

- Each zone has a **valid-block count** kept in memory and in the AG header.
- The cleaner picks victim zones by cost-benefit: `score = age × (1 − u) / (2u)`, where `u` is the fraction of blocks still valid. Old, nearly empty zones are cheapest to clean.
- For each victim, the cleaner reads live blocks, appends them to a GC-stream zone, updates parent pointers, and, after the next checkpoint, issues Zone Reset on the victim.
- The cleaner runs in the background, starting when free zones fall below 15% and stopping at 20%. Under heavy writes it can run in the foreground with a limit, to avoid running out of space.

### 12.2 Conventional mode: segment defragmenter

- No mandatory cleaning. Segments that become sparse (under 25% full, measured over a rolling window) are candidates for compaction.
- Compaction copies live extents into fresh contiguous space in the GC stream and frees the old segment through the discard pipeline (§11.4).
- Compaction is opportunistic and limited to 5% of device bandwidth.

### 12.3 Online defragmentation

Per-file defragmentation is a frontend-visible operation: the frontend exposes it as a defragment request. It rewrites a file's extents into larger runs through the GC stream. It is always safe because CoW never overwrites the old data until the new copy is durable.

---

## 13. Caching and Memory

- **Data cache:** holds file data through the data cache port (§2A.2). An OS adapter uses the host's page cache; the library and user-space frontends use the core cache. Either way there is one data cache, never two.
- **Metadata cache:** in-memory copies of tree nodes, sized at 2% of the configured memory budget by default, LRU with CLOCK approximation. Dirty nodes are pinned until their checkpoint.
- **Inode and name cache:** the frontend may keep its own cache of inodes and name lookups. The core keeps a per-subvolume inode index regardless.
- **Extent cache:** per-inode, holds recently used extents. Avoids tree walks for sequential I/O.
- **Free-space cache:** per AG, a summary of the largest free run and free-block count. The full tree is read only when allocating from that AG.
- **Write-back limit:** dirty data is capped at 20% of the memory budget before writers are throttled, with a separate cap for dirty metadata.

---

## 14. POSIX Semantics and the Frontend Contract

The frontend adapter maps these operations to the host's file interface. The behavior below is the same on every platform; only the mapping changes.

| Operation | How LaxFS implements it |
|-----------|-------------------------|
| `open`, `close`, `read`, `write` | Standard. `write` is buffered unless the caller requests direct I/O or synchronous writes (`O_SYNC`). |
| `lseek` with `SEEK_DATA`, `SEEK_HOLE` | Answered from the extent tree. Holes are extents with no mapping. |
| `fsync`, `fdatasync` | Journal group commit (§8.3). `fdatasync` logs only the size and extent changes needed to read the data back, not timestamp-only changes. |
| `sync`, `syncfs` | Triggers a checkpoint. |
| `rename` | Atomic. A single journal record covers both directory entries and, if the target exists, the unlink of the target. |
| `link`, `unlink` | Updates `nlink`. Blocks are freed when `nlink` is zero and no open file descriptor remains (orphan list in the root tree). |
| `symlink` | Targets up to about 3 KiB are inline in the inode. Longer targets use an extent. |
| `mknod` (char, block, FIFO, socket) | Stored as an inode with `rdev`. FIFOs and sockets have no data. |
| `truncate`, `ftruncate` | Frees extents past the new size through the discard pipeline. |
| `fallocate` | Modes: default (allocate unwritten), `PUNCH_HOLE`, `ZERO_RANGE`, `COLLAPSE_RANGE`, `INSERT_RANGE`. |
| `mmap` | Offered when the frontend can provide mappable pages (an OS adapter that uses the host page cache). Writes to a shared mapping are written back as normal dirty data. Without that support, `mmap` is not offered. |
| `getxattr`, `setxattr`, `listxattr`, `removexattr` | Stored in the xattr tree. Small values (up to 256 bytes) are stored inline in the item. |
| POSIX ACLs | Stored as extended attributes under the names the host uses for ACLs (for example `system.posix_acl_access` and `system.posix_acl_default` on Linux). The core stores bytes; the frontend defines the names. |
| Timestamps | Nanosecond resolution. `atime` uses a relatime-style policy by default: updated only when it is older than `mtime` or `ctime`, or more than 24 hours old. `ctime` changes on any inode change. |
| `chmod`, `chown` | `setuid` and `setgid` bits are cleared on write by a non-owner, as POSIX requires. |
| `flock`, `fcntl` locks | Handled by the frontend. The core provides no lock semantics and needs none. |
| `stat` | Returns `st_blocks` in 512-byte units from `blocks` (4 KiB). |
| Hard links | Supported. The link count is in the inode and is journaled. |
| Quotas | User, group, and project. Usage is counted in the quota tree and updated in the same record as the change. |

---

## 15. Features

### 15.1 Subvolumes and snapshots

- A subvolume is an independent root in the root tree with its own inode and extent trees. Subvolumes can be nested as directories.
- A **read-only snapshot** copies the root pointer of a subvolume. No data is copied. Shared blocks have their refcount incremented in the refcount tree.
- Writing to a shared block allocates new space and decrements the old refcount (CoW).
- Deleting a snapshot is a background operation. It walks the snapshot's trees and decrements refcounts, rate-limited, freeing blocks as their count reaches zero.

### 15.2 Reflinks

- The frontend's clone requests (the host's whole-file and range clone calls, or `copy_file_range` where the host maps it to a reflink) create a second file that shares extents with the first.
- Refcounts are in the refcount tree, keyed by physical block. A shared extent stays shared until every reference is gone.
- Reflinks cost one tree insert per extent, independent of data size.

### 15.3 Quotas

- Limits are per user, group, and project. Soft and hard limits on bytes and inodes.
- Usage is updated inside the same journal record as the change it counts, so quota stays correct across crashes.
- Quota is enforced at allocation time, not at write time, which matches CoW semantics.

### 15.4 Compression and encryption

Described in §10.5 and §10.7. Both are per-file or per-subvolume options recorded in the inode, so they can be mixed on one volume.

### 15.5 Multiple namespaces and mirroring

- A volume may span up to `NN` NVMe namespaces (typically on one or more controllers). Each namespace is a **device** in LaxFS terms.
- Allocation is striped across devices by AG: AG `i` lives on device `i mod ndevices`.
- **Data** may be single, striped, or mirrored (RAID1). Mirrored data is written to two devices from the same CPU's stream, both before the metadata update.
- **Metadata** is always stored in at least two copies (`DUP`), on different devices when more than one exists.
- A read that fails checksum or returns a media error is retried on the other copy and repaired in place.
- The journal may live on a separate namespace (for example, a small, high-endurance one). The layout in §5 is per device, and the journal is a device-level setting.

### 15.6 Self-healing

- Metadata repair: a bad node with a good DUP copy is rewritten from the good copy.
- Data repair: a bad block on a mirrored volume is rewritten from the mirror. Without a mirror, the error is reported and the file's extent is marked `CORRUPT`. Reads of that extent return `EIO`.

---

## 16. Integrity, Reliability, and Scrubbing

### 16.1 Scrub

- A background scrub reads the checksum tree in physical order. Each pass reads allocated blocks in large sequential requests (up to 1 MiB) and verifies CRC32C.
- Scrub runs one full pass every 30 days by default. The rate is capped at 5% of measured device bandwidth.
- Scrub uses the NVMe Verify command for a fast media check where supported, and falls back to full reads where it is not.

### 16.2 Torn writes

- Metadata nodes are written by CoW to fresh space. A torn write leaves the previous copy intact, and the checksum on the new copy fails, so recovery takes the old one.
- Journal records are protected by their CRC32C. A torn record is a torn tail and is discarded (§7.4).
- Writes no larger than AWUPF are atomic on power loss. LaxFS uses that property to avoid double-writes for NODATACOW files and for the AG header.

### 16.3 Drive health

- The SMART/Health log is read every 60 seconds.
- A **critical warning** bit causes LaxFS to stop accepting new writes to the affected device (in a mirror, all writes go to the healthy device), flush, and raise an alert.
- **Media errors** from the Error log are correlated with the last I/O on the same LBA, recorded per device, and trigger a scrub of the affected region.
- **Percentage used** and **available spare** feed the throttle and a warning threshold (default: 80% used).

### 16.4 I/O errors

- A timeout on a command is retried once. A second timeout marks the device as suspect and triggers a controller reset through the block port (the NVMe CC.EN disable-and-enable sequence).
- LaxFS never retries a write that has not been acknowledged by the drive without checking that the data and metadata are still consistent with the checkpoint.

---

## 17. Power and Thermal

### 17.1 Power states

- Background work is timed so the drive can reach its low-power states. LaxFS collects background tasks (scrub, defrag, discard, snapshot deletion) into bursts and idles in between.
- The NVMe Autonomous Power State Transition setting is left to the drive. LaxFS does not change it, but it avoids keeping the drive busy with trickle writes.

### 17.2 Throttling

- Background bandwidth is limited by a token bucket. The default is 10% of measured device bandwidth for the cleaner and 5% for scrub and discard combined.
- Background work pauses when foreground p99 latency exceeds the configured target (default: 2 ms) for more than one second.
- When the drive's composite temperature exceeds `WCTEMP`, LaxFS halves the background rate. At `CCTEMP`, it pauses background work and sends a notification. Host-Controlled Thermal Management, if supported, is used to request the drive's own throttle.

---

## 18. Format Versioning and Feature Flags

- Format version is `major.minor`. A major change is incompatible; a minor change adds features.
- Features are in three masks, as in ext4:
  - `compat`: older code may ignore the feature.
  - `ro_compat`: older code must mount read-only if it does not know the feature.
  - `incompat`: older code must refuse to mount if it does not know the feature.
- Feature examples: `ZONED` (incompat), `COMPRESS_LZ4` (incompat), `ENCRYPT` (incompat), `REFLINK` (ro_compat), `QUOTA_PROJECT` (ro_compat), `PI` (incompat).
- Every on-disk structure has a magic number and CRC32C, so a damaged structure is never silently misread.

---

## 19. Tools

All tools reach storage only through the block port, so each one works on a real namespace or on an image file.

| Tool | Purpose |
|------|---------|
| `mkfs.laxfs` | Format a namespace. Chooses mode (conventional or zoned), AG count, journal lanes, and features. Refuses 512-byte-only LBA formats unless told otherwise. |
| `fsck.laxfs` | Offline check and repair. Walks all trees, verifies every checksum, and rebuilds the free-space trees from the trees themselves if needed. |
| `laxfs-scrub` | Triggers and reports a scrub pass. |
| `laxfs-dump` | Dumps superblock ring, AG headers, trees, and journal lanes. Read-only, used for diagnosis and bug reports. |
| `laxfs-tune` | Changes tunables that do not affect the format: cleaner rate, scrub interval, readahead, compression default. |
| `laxfs-snap` | Creates, lists, and deletes snapshots and subvolumes. |
| `laxfs-health` | Prints the SMART/Health view, the per-device wear, and the write-amplification estimate (device data units written ÷ application bytes written, sampled). |

---

## 20. Performance Model and Targets

### 20.1 Where the time goes

For a 4 KiB random read at queue depth 1 on a typical current NVMe drive, device latency is on the order of tens of microseconds, and host overhead (interrupt, context switch, buffer copy, tree lookup) is comparable. LaxFS removes most host overhead:

- Polled completions remove the interrupt and wakeup.
- The extent cache removes the tree walk for repeated access.
- Scatter-gather descriptors remove the copy from the data cache to a bounce buffer.

### 20.2 Targets

These are design targets to measure against, not promises. They assume a PCIe Gen4 x4 drive with a 4 KiB logical block format and a volatile write cache.

| Workload | Target |
|----------|--------|
| Sequential read, 1 MiB requests, QD 16 | ≥ 90% of drive's rated sequential read |
| Sequential write, 1 MiB, QD 16 | ≥ 90% of drive's rated sequential write (steady state, drive at ≤ 70% full) |
| 4 KiB random read, QD 1, polled | Host overhead ≤ 5 µs over device latency |
| 4 KiB random read, QD 128 | ≥ 90% of drive's rated random read IOPS |
| `fsync` on a 4 KiB append, QD 1 | ≤ 2× single-write latency of the drive |
| Write amplification, 70% full, mixed workload | ≤ 1.3 |
| Mount time, after power loss with full journal | ≤ 1 s |
| Scrub of a full 1 TiB volume at the default throttle (5% of a ~7 GB/s drive) | ≤ 2 hours per pass; passes run every 30 days by default |

### 20.3 How to measure

- Use `fio` or an equivalent tool, with a fixed job file per row of §20.2. Run it through the frontend adapter for file results, and directly on the block port for device results.
- Measure write amplification with the drive's SMART "data units written" counter (units of 1000 × 512 bytes) divided by bytes the application wrote, over the same interval.
- Latency is reported as p50, p99, and p99.9, not averages.

---

## 21. Testing and Verification

### 21.1 Correctness

- **POSIX conformance suite** (a pjdfstest-style suite) run through the frontend adapter, covering the features in §14. Failures are triaged into "not implemented" versus "bug".
- **Generic filesystem stress suite** run through the same adapter.
- **Property tests** on the B-tree and allocator, with a model implementation in user space that is compared operation by operation.
- **Format tests:** every structure round-trips through the encoder and decoder, and `fsck.laxfs` agrees with the model on random images.

### 21.2 Crash consistency

- **Power-cut simulation:** the simulated device records every write, and the disk state is replayed up to every write boundary. Each state must mount to a checkpoint or a valid journal prefix.
- **Torn writes:** writes are cut at sector boundaries and at AWUPF boundaries, in addition to whole-write boundaries.
- **Fault injection:** the simulated device drops, delays, reorders, and tears writes on demand. Real NVMe error injection is used where the drive or an emulator supports it.

### 21.3 NVMe-specific

- **Zoned mode:** tested on QEMU's NVMe emulation with `zoned=true`, and on a zoned drive. Zone state is checked against the write pointer after every crash.
- **Queue behavior:** tests with fewer I/O queues than CPUs, to exercise the shared-queue mapping.
- **Discard:** tests that no block is discarded before its freeing checkpoint is durable (checked against the log).

### 21.4 Performance regressions

- The §20 benchmarks run on every change to the allocator, the journal, or the I/O engine. A regression of more than 5% on any row blocks the change.

---

## 22. Implementation Plan

Each phase ends with a working, testable artifact.

| Phase | Scope | Exit criterion |
|-------|-------|----------------|
| 0. Format | This document turned into header files. Encoders and decoders with round-trip tests. Model allocator in user space. | Round-trip tests pass; model passes property tests. |
| 1. Single-device, conventional | CoW trees, superblock ring, journal lanes, checkpoint, recovery, basic POSIX through a user-space frontend adapter. `mkfs`, `fsck`, `laxfs-dump`. | POSIX conformance suite passes except documented gaps; power-cut tests pass. |
| 2. Integrity and features | CRC32C everywhere, scrub, snapshots, reflinks, quotas, xattrs, ACLs. | Scrub detects injected corruption; snapshot and reflink tests pass. |
| 3. NVMe I/O engine | Queue per execution context, polled reads, batched asynchronous submission, scatter-gather, discard pipeline, flush policy, device offload where reported. | §20 targets met on at least one drive. |
| 4. Zoned mode | Zone allocator, Zone Append, log cleaner, checkpoint zones. | Zoned tests pass on emulator and hardware; WA target met. |
| 5. Optional features | Compression, encryption, multi-device mirroring and striping, PI. | Each feature has its own test suite and feature flag. |
| 6. Hardening | Long-running soak tests, fuzzing of every decoder, documented recovery procedures. | 30 days of soak with power-cut injection and no data loss in the model. |

### 22.1 Implementation language and platform

- Core: portable C (C99 or later). The core includes no operating-system headers and calls no system service; everything it needs comes through the ports in §2A. One shared header defines the on-disk format for the core, every tool, and every adapter.
- First target: a user-space library with a simulated block device and a test harness. The first frontend is a user-space adapter, so the filesystem can be mounted and tested with no kernel code at all.
- Later targets: one adapter per host. Each adapter supplies the six ports (§2A.2) and a frontend. The format and the core do not change between hosts.
- Host-specific code is confined to adapter directories. The core builds with no host-specific flags.

---

## 23. Risks and Open Questions

### 23.1 Risks

| Risk | Mitigation |
|------|------------|
| CoW causes fragmentation under random overwrite | Defragmenter (§12.2), NODATACOW for hot database files, and hot/cold streams. |
| Cleaning cost in zoned mode is unpredictable at high utilization | Reserved cleaner space (§9.5), cost-benefit victim choice, and a 90% utilization warning. |
| Drive firmware lies about flush or atomic-write behavior | Checksum every block and every node, so a lie shows up as a detected inconsistency rather than silent corruption. Document the requirement for drives with reliable flush. |
| Discard is slow on some drives and blocks the cleaner | Discard is rate-limited and batched, and runs separately from foreground I/O. |
| Journal lanes waste space when most CPUs are idle | Lane count is a `mkfs` choice; the default is 8. |
| Hash-table directories degrade under adversarial names | Keyed SipHash (§6.5). |

### 23.2 Open questions

These do not block Phase 0. Each has a default in this document, which should be changed only with a reason.

1. **Which frontend adapter first?** Default: the user-space library and frontend (§22.1). Host adapters come after the format is stable.
2. **Lane count default?** Default: 8, to be measured on the target machine.
3. **Checksum algorithm?** Default: CRC32C. Revisit if a strong hash is needed for dedup or for end-to-end integrity claims beyond bit-rot detection.
4. **Compression default?** Default: off. LZ4 when enabled.
5. **Should data on mirrored volumes be written to both devices in parallel?** Default: yes, from the same CPU's stream.

---

## Appendix A: NVMe Feature to LaxFS Mechanism

| NVMe feature | LaxFS mechanism | Section |
|--------------|-----------------|---------|
| Up to 65,535 I/O queue pairs, deep queues | Queue per CPU; batched submission; QD 32–128 per queue | §11.1–11.3 |
| Polled completion | Polled completions for the read path where the block port supports it; callbacks for background work | §11.1 |
| Optimal write size (NOWS) | Allocation runs and write requests aligned to NOWS | §9.1 |
| Preferred deallocate granularity (NPDG) | Discard ranges aligned to NPDG | §11.4 |
| Deallocate (TRIM) | Discard after the freeing checkpoint is durable | §11.4 |
| Volatile write cache, FLUSH, FUA | FUA on journal records; one FLUSH per checkpoint; skipped when VWC is clear | §11.5 |
| Atomic write unit (AWUPF) | Torn-write protection for NODATACOW writes and the AG header | §10.4, §16.2 |
| Protection information | End-to-end PI for data and checksum path | §10.6 |
| Zoned Namespace, Zone Append | Zoned mode: one segment per zone, parallel append, zone reset | §4.2, §12.1 |
| Max Active / Open Resources | Stream count capped by MAR and MOR | §9.4 |
| Write Zeroes | Zeroing of new allocations that must read as zero | §11.6 |
| Verify | Fast media check during scrub | §11.6, §16.1 |
| Simple Copy | Cleaner moves data inside the drive | §11.6, §12.2 |
| Compare-and-Write (fused) | Single-block atomic updates where journal is not needed | §11.6 |
| SMART/Health log | Throttling, critical-warning handling, write-amplification measurement | §16.3, §17, §20.3 |
| Error log | Correlation of media errors with I/O | §16.3 |
| Temperature thresholds (WCTEMP, CCTEMP) | Background throttling | §17.2 |
| Multiple namespaces | Journal on a separate namespace; mirroring and striping | §15.5 |

---

## Appendix B: How LaxFS Differs From Existing Filesystems

| Filesystem | Model | Where LaxFS differs |
|------------|-------|---------------------|
| ext4 | In-place update with journal; bitmap allocation; checksums on metadata (file data is not checksummed by default) | LaxFS does not overwrite in place by default, checksums all data, and designs discard and allocation around drive write sizes. |
| XFS | Allocation groups, B-tree metadata, delayed allocation, journaled metadata | Similar allocation groups and delayed allocation. LaxFS uses CoW trees for all metadata and has a per-CPU journal, not one log. |
| Btrfs | CoW B-trees, checksum tree, subvolumes, snapshots, reflinks | Same core model. LaxFS adds NVMe-specific allocation, the journal lanes, the discard discipline, ZNS mode, and the superblock ring. |
| ZFS | CoW, transaction groups, 128 KiB records, pool-level RAID | ZFS's transaction groups are batched per pool. LaxFS uses per-CPU lanes and per-AG allocation, and it targets flash-specific behavior explicitly. |
| F2FS | Log-structured, designed for flash; supports zoned block devices | F2FS is log-structured throughout. LaxFS uses CoW trees for metadata, so it is not a pure log. |

---

## Appendix C: Glossary

- **AG:** allocation group. An independent region of space with its own free-space trees and lock.
- **CoW:** copy-on-write. New data goes to new space; pointers are switched only after the new copy is durable.
- **FUA:** force unit access. A write flag that completes only after the data reaches non-volatile media.
- **FTL:** flash translation layer. The drive's firmware that maps logical blocks to physical flash pages.
- **Lane:** one of the journal's independent append logs, written by a set of CPUs.
- **NOWS:** optimal write size reported by Identify Namespace.
- **Segment:** LaxFS's allocation unit, 2 MiB in conventional mode, one zone in zoned mode.
- **Stream:** an open allocation point for one temperature of data, per CPU group.
- **ZNS:** Zoned Namespace, an NVMe command set where each zone must be written sequentially.
