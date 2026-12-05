/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * format.h - the LaxFS on-disk format (DESIGN.md sections 5 to 8).
 *
 * Every structure is encoded field by field, little-endian, into a caller's
 * buffer. Nothing is cast from memory, so the layout does not depend on the
 * compiler's struct padding. Each encode has a matching decode that checks
 * magic numbers, checksums and ranges before it returns success.
 */
#ifndef LAXFS_FORMAT_H
#define LAXFS_FORMAT_H

#include <stddef.h>
#include <stdint.h>

/* ---- fixed geometry (DESIGN.md 5) ---- */
#define LAXFS_BLOCK_SHIFT     12
#define LAXFS_BLOCK_SIZE      (1u << LAXFS_BLOCK_SHIFT)      /* 4 KiB */
#define LAXFS_NODE_SHIFT      14
#define LAXFS_NODE_SIZE       (1u << LAXFS_NODE_SHIFT)       /* 16 KiB */
#define LAXFS_SEGMENT_SHIFT   21
#define LAXFS_SEGMENT_SIZE    (1u << LAXFS_SEGMENT_SHIFT)    /* 2 MiB */
#define LAXFS_SB_SLOT_SIZE    LAXFS_BLOCK_SIZE               /* superblock slot */
#define LAXFS_SB_RING_SLOTS   64
#define LAXFS_EXTENT_MAX_BLOCKS (128u * 1024 * 1024 / LAXFS_BLOCK_SIZE)

/* ---- magic numbers ---- */
#define LAXFS_SUPER_MAGIC     0x0100005341584c53ull  /* "LAXFS\x01\0\0" */
#define LAXFS_NODE_MAGIC      0x4C4E4F44u            /* "LNOD" */
#define LAXFS_LOG_MAGIC       0x4C4C4F47u            /* "LLOG" */

/* ---- superblock mode (super.mode) ---- */
enum laxfs_mode {
	LAXFS_MODE_CONVENTIONAL = 0,
	LAXFS_MODE_ZONED = 1,
};

/* ---- feature masks (DESIGN.md 18) ---- */
/* No incompat feature is understood yet, so any incompat bit refuses mount. */
#define LAXFS_INCOMPAT_KNOWN  0ull

/* ---- node header (DESIGN.md 6.1): 96 bytes at the start of a node ---- */
#define LAXFS_NODE_HDR_SIZE   96
#define LAXFS_FSID_LEN        16

struct laxfs_node_hdr {
	uint32_t magic;
	uint32_t crc32c;
	uint64_t generation;
	uint64_t logical_addr;
	uint64_t tree_id;
	uint64_t owner_ino;
	uint16_t level;
	uint16_t nritems;
	uint16_t flags;
	uint8_t  fsid[LAXFS_FSID_LEN];
};

/* ---- superblock (DESIGN.md 6.2): one 4 KiB ring slot ---- */
#define LAXFS_SB_CRC_OFFSET   (LAXFS_SB_SLOT_SIZE - 4)
#define LAXFS_LABEL_LEN       64
#define LAXFS_UUID_LEN        16

struct laxfs_super {
	uint32_t version_major, version_minor;
	uint8_t  uuid[LAXFS_UUID_LEN];
	uint8_t  label[LAXFS_LABEL_LEN];
	uint64_t generation;
	uint64_t total_blocks;
	uint32_t block_shift;
	uint32_t node_shift;
	uint32_t segment_shift;
	uint32_t ag_count;
	uint32_t mode;
	uint64_t feat_compat, feat_ro_compat, feat_incompat;
	uint64_t root_tree_addr;
	uint64_t journal_start, journal_len;
	uint64_t journal_head_seq;
	uint64_t free_pending_addr;
	uint32_t csum_type;
	uint32_t pi_type;
};

/* ---- inode record (DESIGN.md 6.4): fixed 256 bytes; inline data not yet ---- */
#define LAXFS_INODE_SIZE      256

struct laxfs_inode {
	uint64_t ino;
	uint32_t mode, uid, gid, nlink, flags;
	uint64_t size, blocks;
	uint64_t atime_s, mtime_s, ctime_s, btime_s;
	uint32_t atime_ns, mtime_ns, ctime_ns, btime_ns;
	uint64_t generation;
	uint32_t project_id, rdev;
	uint64_t xattr_root, extent_root;
	uint8_t  csum_type, compress_type, enc_type;
};

/* ---- extent value (DESIGN.md 6.6): the key is (ino, EXTENT, file_offset) ---- */
#define LAXFS_EXTENT_VAL_SIZE 16
#define LAXFS_EXT_UNWRITTEN   0x1u
#define LAXFS_EXT_COMPRESSED  0x2u
#define LAXFS_EXT_SHARED      0x4u
#define LAXFS_EXT_HOLE        0x8u
#define LAXFS_EXT_KNOWN_FLAGS 0xfu

struct laxfs_extent_val {
	uint64_t phys_block;
	uint32_t length_blocks;
	uint32_t flags;
};

/* ---- log record header (DESIGN.md 8.2): 32 bytes, payload follows ---- */
#define LAXFS_LOG_HDR_SIZE    32

enum laxfs_log_type {
	LAXFS_LOG_INODE = 1,
	LAXFS_LOG_EXTENT_ADD,
	LAXFS_LOG_EXTENT_DEL,
	LAXFS_LOG_DIR_ADD,
	LAXFS_LOG_DIR_DEL,
	LAXFS_LOG_XATTR,
	LAXFS_LOG_QUOTA,
	LAXFS_LOG_COMMIT,
};

struct laxfs_log_hdr {
	uint64_t seq;
	uint64_t generation;
	uint32_t type;
	uint32_t len;               /* payload bytes after the header */
};

/*
 * Error codes. Negative, zero is success. Decode functions return
 * LAXFS_EBADFMT for anything that is not a well-formed structure of the
 * expected kind (wrong magic, bad checksum, out-of-range field).
 */
#define LAXFS_OK          0
#define LAXFS_EINVAL     (-1)
#define LAXFS_EBADFMT    (-2)
#define LAXFS_ENOSPC     (-3)
#define LAXFS_ENOMEM     (-4)
#define LAXFS_EINCOMPAT  (-5)
#define LAXFS_ENOENT     (-6)
#define LAXFS_EIO        (-7)

/* ---- superblock ---- */

/* Encode into a 4 KiB slot; fills the CRC over everything before it. */
int laxfs_super_encode(const struct laxfs_super *sb, uint8_t slot[LAXFS_SB_SLOT_SIZE]);

/* Decode and validate one slot. Checks magic, CRC, geometry and features. */
int laxfs_super_decode(const uint8_t slot[LAXFS_SB_SLOT_SIZE], struct laxfs_super *sb);

/*
 * Scan a ring of slots (ring points at n * LAXFS_SB_SLOT_SIZE bytes) and
 * return the index of the valid slot with the highest generation, in *best.
 * Returns LAXFS_EBADFMT if no slot is valid.
 */
int laxfs_super_pick(const uint8_t *ring, unsigned n, unsigned *best);

/* ---- node header ---- */

/* Encode into the first 96 bytes of node. Call laxfs_node_seal() after the
 * items are written; the CRC covers the whole node. */
int laxfs_node_hdr_encode(const struct laxfs_node_hdr *h, uint8_t *node, size_t node_len);
int laxfs_node_hdr_decode(const uint8_t *node, size_t node_len, struct laxfs_node_hdr *h);

/* Set the header CRC over the node, skipping the CRC field itself. */
int laxfs_node_seal(uint8_t *node, size_t node_len);

/* Check magic and CRC of a whole node. */
int laxfs_node_verify(const uint8_t *node, size_t node_len);

/* ---- inode ---- */
int laxfs_inode_encode(const struct laxfs_inode *ino, uint8_t *buf, size_t len);
int laxfs_inode_decode(const uint8_t *buf, size_t len, struct laxfs_inode *ino);

/* ---- extent value ---- */
int laxfs_extent_encode(const struct laxfs_extent_val *e, uint8_t *buf, size_t len);
int laxfs_extent_decode(const uint8_t *buf, size_t len, struct laxfs_extent_val *e);

/* ---- log record ---- */

/*
 * Encode a record: header then payload, total hdr+payload_len bytes into buf.
 * The CRC covers the header (except its CRC field) and the payload.
 */
int laxfs_log_encode(const struct laxfs_log_hdr *h, const uint8_t *payload,
		     uint8_t *buf, size_t buf_len, size_t *out_len);

/*
 * Decode and verify one record at buf. On success *out_len is the total
 * record length (header plus payload), so a scanner can step to the next one.
 */
int laxfs_log_decode(const uint8_t *buf, size_t buf_len, struct laxfs_log_hdr *h,
		     const uint8_t **payload, size_t *out_len);

#endif
