/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * tree.h - B-tree nodes and the read cursor (DESIGN.md 6.1 and 6.3).
 *
 * Version 0 keeps the whole filesystem in one tree. Items are keyed by
 * (ino, type, offset):
 *
 *   (ino, LAXFS_IT_INODE, 0)          inode record, 256 bytes (format.h)
 *   (dir, LAXFS_IT_DIR, name_hash)   directory entry (dir.h)
 *   (ino, LAXFS_IT_EXTENT, offset)   extent value, 16 bytes (format.h)
 *
 * A node holds a 96-byte header, then one 24-byte slot per item (the key
 * and the offset and length of its value), with the values packed from the
 * end of the node. Leaves hold items; internal nodes hold, for each child,
 * the child's first key and the child's address as an 8-byte value.
 *
 * The cursor reads nodes through a caller-supplied function, so the same
 * code runs on the host and in the kernel.
 */
#ifndef LAXFS_TREE_H
#define LAXFS_TREE_H

#include <stddef.h>
#include <stdint.h>
#include <laxfs/format.h>

#define LAXFS_KEY_ENC_SIZE   20   /* ino u64, type u32, offset u64 */
#define LAXFS_SLOT_SIZE      24   /* key, value offset u16, value length u16 */
#define LAXFS_CHILD_VAL_SIZE 8    /* internal node value: child address */
#define LAXFS_MAX_DEPTH      4    /* tree levels, leaves at 0 */

enum laxfs_item_type {
	LAXFS_IT_INODE = 1,
	LAXFS_IT_DIR = 2,
	LAXFS_IT_EXTENT = 3,
};

struct laxfs_key {
	uint64_t ino;
	uint32_t type;
	uint64_t offset;
};

/* Order keys by ino, then type, then offset. */
int laxfs_key_cmp(const struct laxfs_key *a, const struct laxfs_key *b);

/*
 * Node encoding. laxfs_node_put writes a complete node into node[node_len]:
 * the header from h (nritems is set here), the slots, the values, and the
 * CRC. vals[i] points at vlens[i] bytes. Returns LAXFS_ENOSPC if the items
 * do not fit.
 */
int laxfs_node_put(uint8_t *node, size_t node_len, struct laxfs_node_hdr *h,
		   const struct laxfs_key *keys, const uint8_t *const *vals,
		   const uint16_t *vlens, unsigned n);

/* Bytes a node needs for n items whose values total value_bytes. */
size_t laxfs_node_used(unsigned n, size_t value_bytes);

/*
 * Read item i of a verified node. Checks that the slot and the value lie
 * inside the node, and returns LAXFS_EBADFMT if not.
 */
int laxfs_node_item(const uint8_t *node, size_t node_len, unsigned i,
		    struct laxfs_key *key, const uint8_t **val, size_t *vlen);

/* ---- reading ---- */

/* Read len bytes at byte offset off of the volume. Returns LAXFS_OK or an
 * error from the device. */
struct laxfs_dev {
	void *ctx;
	int (*read)(void *ctx, uint64_t off, void *buf, size_t len);
};

/*
 * A cursor walks the leaves in key order. The caller supplies bufs, which
 * must hold LAXFS_MAX_DEPTH nodes of LAXFS_NODE_SIZE bytes each; the cursor
 * keeps one node per level on its path to the current item.
 */
struct laxfs_cursor {
	const struct laxfs_dev *dev;
	uint8_t *bufs;
	int top;                              /* level of the root node */
	int valid;                            /* 1 when positioned on an item */
	unsigned pos[LAXFS_MAX_DEPTH];        /* current slot at each level */
	unsigned nr[LAXFS_MAX_DEPTH];         /* item count at each level */
};

/* Prepare a cursor. bufs must hold LAXFS_MAX_DEPTH * LAXFS_NODE_SIZE bytes. */
void laxfs_cursor_init(struct laxfs_cursor *c, const struct laxfs_dev *dev,
		       uint8_t *bufs);

/*
 * Position the cursor on the first item whose key is not less than key.
 * If there is none, the cursor is not valid. Returns LAXFS_OK, or an error
 * if a node is unreadable or malformed.
 */
int laxfs_cursor_seek(struct laxfs_cursor *c, uint64_t root,
		      const struct laxfs_key *key);

/* Step to the next item in key order; the cursor becomes invalid at the end. */
int laxfs_cursor_next(struct laxfs_cursor *c);

/* Copy out the current item. Returns LAXFS_EINVAL if the cursor is not valid. */
int laxfs_cursor_item(const struct laxfs_cursor *c, struct laxfs_key *key,
		      const uint8_t **val, size_t *vlen);

/*
 * Find one exact key. Returns LAXFS_OK with the value, or LAXFS_ENOENT if
 * the key is absent. The value points into c->bufs and is valid until the
 * cursor moves.
 */
int laxfs_tree_find(struct laxfs_cursor *c, uint64_t root,
		    const struct laxfs_key *key, const uint8_t **val, size_t *vlen);

#endif
