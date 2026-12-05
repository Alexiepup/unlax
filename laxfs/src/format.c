// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * format.c - encoders and decoders for the LaxFS on-disk structures.
 *
 * Offsets are written out explicitly so each one can be checked against
 * DESIGN.md. Nothing here allocates memory or calls an operating-system
 * service.
 */
#include <laxfs/port.h>
#include <laxfs/crc32c.h>
#include <laxfs/format.h>

/* ---- little-endian helpers ---- */

static void put8(uint8_t *b, size_t off, uint8_t v) { b[off] = v; }

static void put16(uint8_t *b, size_t off, uint16_t v)
{
	b[off] = v & 0xff;
	b[off + 1] = (v >> 8) & 0xff;
}

static void put32(uint8_t *b, size_t off, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		b[off + i] = (v >> (8 * i)) & 0xff;
}

static void put64(uint8_t *b, size_t off, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		b[off + i] = (v >> (8 * i)) & 0xff;
}

static uint8_t get8(const uint8_t *b, size_t off) { return b[off]; }

static uint16_t get16(const uint8_t *b, size_t off)
{
	return (uint16_t)(b[off] | (b[off + 1] << 8));
}

static uint32_t get32(const uint8_t *b, size_t off)
{
	uint32_t v = 0;

	for (int i = 3; i >= 0; i--)
		v = (v << 8) | b[off + i];
	return v;
}

static uint64_t get64(const uint8_t *b, size_t off)
{
	uint64_t v = 0;

	for (int i = 7; i >= 0; i--)
		v = (v << 8) | b[off + i];
	return v;
}

/* CRC over buf[0..len) except the 4-byte field at crc_off. */
static uint32_t crc_skipping(const uint8_t *buf, size_t len, size_t crc_off)
{
	uint32_t c = 0xffffffffu;

	c = laxfs_crc32c_update(c, buf, crc_off);
	c = laxfs_crc32c_update(c, buf + crc_off + 4, len - crc_off - 4);
	return c ^ 0xffffffffu;
}

/* ---- superblock ---- */

/* Offsets within the 4 KiB slot (DESIGN.md 6.2). */
#define SB_MAGIC        0
#define SB_VMAJOR       8
#define SB_VMINOR       12
#define SB_UUID         16
#define SB_LABEL        32
#define SB_GENERATION   96
#define SB_TOTAL_BLOCKS 104
#define SB_BLOCK_SHIFT  112
#define SB_NODE_SHIFT   116
#define SB_SEGMENT_SHIFT 120
#define SB_AG_COUNT     124
#define SB_MODE         128
#define SB_FEAT_COMPAT  136
#define SB_FEAT_RO      144
#define SB_FEAT_INCOMPAT 152
#define SB_ROOT_TREE    160
#define SB_JOURNAL_START 168
#define SB_JOURNAL_LEN  176
#define SB_JOURNAL_SEQ  184
#define SB_FREE_PENDING 192
#define SB_CSUM_TYPE    200
#define SB_PI_TYPE      204

int laxfs_super_encode(const struct laxfs_super *sb, uint8_t slot[LAXFS_SB_SLOT_SIZE])
{
	if (!sb || !slot)
		return LAXFS_EINVAL;
	memset(slot, 0, LAXFS_SB_SLOT_SIZE);
	put64(slot, SB_MAGIC, LAXFS_SUPER_MAGIC);
	put32(slot, SB_VMAJOR, sb->version_major);
	put32(slot, SB_VMINOR, sb->version_minor);
	memcpy(slot + SB_UUID, sb->uuid, LAXFS_UUID_LEN);
	memcpy(slot + SB_LABEL, sb->label, LAXFS_LABEL_LEN);
	put64(slot, SB_GENERATION, sb->generation);
	put64(slot, SB_TOTAL_BLOCKS, sb->total_blocks);
	put32(slot, SB_BLOCK_SHIFT, sb->block_shift);
	put32(slot, SB_NODE_SHIFT, sb->node_shift);
	put32(slot, SB_SEGMENT_SHIFT, sb->segment_shift);
	put32(slot, SB_AG_COUNT, sb->ag_count);
	put32(slot, SB_MODE, sb->mode);
	put64(slot, SB_FEAT_COMPAT, sb->feat_compat);
	put64(slot, SB_FEAT_RO, sb->feat_ro_compat);
	put64(slot, SB_FEAT_INCOMPAT, sb->feat_incompat);
	put64(slot, SB_ROOT_TREE, sb->root_tree_addr);
	put64(slot, SB_JOURNAL_START, sb->journal_start);
	put64(slot, SB_JOURNAL_LEN, sb->journal_len);
	put64(slot, SB_JOURNAL_SEQ, sb->journal_head_seq);
	put64(slot, SB_FREE_PENDING, sb->free_pending_addr);
	put32(slot, SB_CSUM_TYPE, sb->csum_type);
	put32(slot, SB_PI_TYPE, sb->pi_type);
	/* Bytes up to the CRC are the checksummed region; the CRC is last. */
	put32(slot, LAXFS_SB_CRC_OFFSET, laxfs_crc32c(slot, LAXFS_SB_CRC_OFFSET));
	return LAXFS_OK;
}

/* Magic and CRC only: the structural test used when choosing a slot. */
static int super_is_intact(const uint8_t *slot)
{
	if (get64(slot, SB_MAGIC) != LAXFS_SUPER_MAGIC)
		return 0;
	return get32(slot, LAXFS_SB_CRC_OFFSET) ==
	       laxfs_crc32c(slot, LAXFS_SB_CRC_OFFSET);
}

int laxfs_super_decode(const uint8_t slot[LAXFS_SB_SLOT_SIZE], struct laxfs_super *sb)
{
	if (!slot || !sb)
		return LAXFS_EINVAL;
	if (!super_is_intact(slot))
		return LAXFS_EBADFMT;

	sb->version_major = get32(slot, SB_VMAJOR);
	sb->version_minor = get32(slot, SB_VMINOR);
	memcpy(sb->uuid, slot + SB_UUID, LAXFS_UUID_LEN);
	memcpy(sb->label, slot + SB_LABEL, LAXFS_LABEL_LEN);
	sb->generation = get64(slot, SB_GENERATION);
	sb->total_blocks = get64(slot, SB_TOTAL_BLOCKS);
	sb->block_shift = get32(slot, SB_BLOCK_SHIFT);
	sb->node_shift = get32(slot, SB_NODE_SHIFT);
	sb->segment_shift = get32(slot, SB_SEGMENT_SHIFT);
	sb->ag_count = get32(slot, SB_AG_COUNT);
	sb->mode = get32(slot, SB_MODE);
	sb->feat_compat = get64(slot, SB_FEAT_COMPAT);
	sb->feat_ro_compat = get64(slot, SB_FEAT_RO);
	sb->feat_incompat = get64(slot, SB_FEAT_INCOMPAT);
	sb->root_tree_addr = get64(slot, SB_ROOT_TREE);
	sb->journal_start = get64(slot, SB_JOURNAL_START);
	sb->journal_len = get64(slot, SB_JOURNAL_LEN);
	sb->journal_head_seq = get64(slot, SB_JOURNAL_SEQ);
	sb->free_pending_addr = get64(slot, SB_FREE_PENDING);
	sb->csum_type = get32(slot, SB_CSUM_TYPE);
	sb->pi_type = get32(slot, SB_PI_TYPE);

	/* Geometry this code can use. These are format limits, not tunables. */
	if (sb->block_shift != LAXFS_BLOCK_SHIFT || sb->node_shift != LAXFS_NODE_SHIFT)
		return LAXFS_EBADFMT;
	if (sb->segment_shift < sb->node_shift || sb->segment_shift > 40)
		return LAXFS_EBADFMT;
	if (sb->mode != LAXFS_MODE_CONVENTIONAL && sb->mode != LAXFS_MODE_ZONED)
		return LAXFS_EBADFMT;
	if (sb->ag_count == 0 || sb->total_blocks == 0 || sb->csum_type != 0)
		return LAXFS_EBADFMT;
	/* Refuse features this code does not understand (DESIGN.md 18). */
	if (sb->feat_incompat & ~LAXFS_INCOMPAT_KNOWN)
		return LAXFS_EINCOMPAT;
	return LAXFS_OK;
}

int laxfs_super_pick(const uint8_t *ring, unsigned n, unsigned *best)
{
	int found = 0;
	uint64_t best_gen = 0;

	if (!ring || !best)
		return LAXFS_EINVAL;
	for (unsigned i = 0; i < n; i++) {
		const uint8_t *slot = ring + (size_t)i * LAXFS_SB_SLOT_SIZE;
		uint64_t gen;

		if (!super_is_intact(slot))
			continue;
		gen = get64(slot, SB_GENERATION);
		if (!found || gen > best_gen) {
			found = 1;
			best_gen = gen;
			*best = i;
		}
	}
	return found ? LAXFS_OK : LAXFS_EBADFMT;
}

/* ---- node header ---- */

#define NH_MAGIC      0
#define NH_CRC        4
#define NH_GENERATION 8
#define NH_LOGICAL    16
#define NH_TREE_ID    24
#define NH_OWNER_INO  32
#define NH_LEVEL      40
#define NH_NRITEMS    42
#define NH_FLAGS      44
#define NH_FSID       46

int laxfs_node_hdr_encode(const struct laxfs_node_hdr *h, uint8_t *node, size_t node_len)
{
	if (!h || !node || node_len < LAXFS_NODE_HDR_SIZE)
		return LAXFS_EINVAL;
	memset(node, 0, LAXFS_NODE_HDR_SIZE);
	put32(node, NH_MAGIC, LAXFS_NODE_MAGIC);
	put64(node, NH_GENERATION, h->generation);
	put64(node, NH_LOGICAL, h->logical_addr);
	put64(node, NH_TREE_ID, h->tree_id);
	put64(node, NH_OWNER_INO, h->owner_ino);
	put16(node, NH_LEVEL, h->level);
	put16(node, NH_NRITEMS, h->nritems);
	put16(node, NH_FLAGS, h->flags);
	memcpy(node + NH_FSID, h->fsid, LAXFS_FSID_LEN);
	return LAXFS_OK;
}

int laxfs_node_hdr_decode(const uint8_t *node, size_t node_len, struct laxfs_node_hdr *h)
{
	if (!node || !h || node_len < LAXFS_NODE_HDR_SIZE)
		return LAXFS_EINVAL;
	if (get32(node, NH_MAGIC) != LAXFS_NODE_MAGIC)
		return LAXFS_EBADFMT;
	h->magic = LAXFS_NODE_MAGIC;
	h->crc32c = get32(node, NH_CRC);
	h->generation = get64(node, NH_GENERATION);
	h->logical_addr = get64(node, NH_LOGICAL);
	h->tree_id = get64(node, NH_TREE_ID);
	h->owner_ino = get64(node, NH_OWNER_INO);
	h->level = get16(node, NH_LEVEL);
	h->nritems = get16(node, NH_NRITEMS);
	h->flags = get16(node, NH_FLAGS);
	memcpy(h->fsid, node + NH_FSID, LAXFS_FSID_LEN);
	return LAXFS_OK;
}

int laxfs_node_seal(uint8_t *node, size_t node_len)
{
	if (!node || node_len != LAXFS_NODE_SIZE)
		return LAXFS_EINVAL;
	put32(node, NH_CRC, crc_skipping(node, node_len, NH_CRC));
	return LAXFS_OK;
}

int laxfs_node_verify(const uint8_t *node, size_t node_len)
{
	if (!node || node_len != LAXFS_NODE_SIZE)
		return LAXFS_EINVAL;
	if (get32(node, NH_MAGIC) != LAXFS_NODE_MAGIC)
		return LAXFS_EBADFMT;
	if (get32(node, NH_CRC) != crc_skipping(node, node_len, NH_CRC))
		return LAXFS_EBADFMT;
	return LAXFS_OK;
}

/* ---- inode (DESIGN.md 6.4) ---- */

int laxfs_inode_encode(const struct laxfs_inode *in, uint8_t *buf, size_t len)
{
	size_t o = 0;

	if (!in || !buf || len < LAXFS_INODE_SIZE)
		return LAXFS_EINVAL;
	memset(buf, 0, LAXFS_INODE_SIZE);
	put64(buf, 0, in->ino);            o = 8;
	put32(buf, o, in->mode);           o += 4;
	put32(buf, o, in->uid);            o += 4;
	put32(buf, o, in->gid);            o += 4;
	put32(buf, o, in->nlink);          o += 4;
	put32(buf, o, in->flags);          o += 4;
	put64(buf, o, in->size);           o += 8;
	put64(buf, o, in->blocks);         o += 8;
	put64(buf, o, in->atime_s);        o += 8;
	put64(buf, o, in->mtime_s);        o += 8;
	put64(buf, o, in->ctime_s);        o += 8;
	put64(buf, o, in->btime_s);        o += 8;
	put32(buf, o, in->atime_ns);       o += 4;
	put32(buf, o, in->mtime_ns);       o += 4;
	put32(buf, o, in->ctime_ns);       o += 4;
	put32(buf, o, in->btime_ns);       o += 4;
	put64(buf, o, in->generation);     o += 8;
	put32(buf, o, in->project_id);     o += 4;
	put32(buf, o, in->rdev);           o += 4;
	put64(buf, o, in->xattr_root);     o += 8;
	put64(buf, o, in->extent_root);    o += 8;
	put8(buf, o, in->csum_type);       o += 1;
	put8(buf, o, in->compress_type);   o += 1;
	put8(buf, o, in->enc_type);
	/* The rest, up to LAXFS_INODE_SIZE, stays zero (reserved). */
	return LAXFS_OK;
}

int laxfs_inode_decode(const uint8_t *buf, size_t len, struct laxfs_inode *in)
{
	size_t o = 0;

	if (!buf || !in || len < LAXFS_INODE_SIZE)
		return LAXFS_EINVAL;
	in->ino = get64(buf, 0);           o = 8;
	in->mode = get32(buf, o);          o += 4;
	in->uid = get32(buf, o);           o += 4;
	in->gid = get32(buf, o);           o += 4;
	in->nlink = get32(buf, o);         o += 4;
	in->flags = get32(buf, o);         o += 4;
	in->size = get64(buf, o);          o += 8;
	in->blocks = get64(buf, o);        o += 8;
	in->atime_s = get64(buf, o);       o += 8;
	in->mtime_s = get64(buf, o);       o += 8;
	in->ctime_s = get64(buf, o);       o += 8;
	in->btime_s = get64(buf, o);       o += 8;
	in->atime_ns = get32(buf, o);      o += 4;
	in->mtime_ns = get32(buf, o);      o += 4;
	in->ctime_ns = get32(buf, o);      o += 4;
	in->btime_ns = get32(buf, o);      o += 4;
	in->generation = get64(buf, o);    o += 8;
	in->project_id = get32(buf, o);    o += 4;
	in->rdev = get32(buf, o);          o += 4;
	in->xattr_root = get64(buf, o);    o += 8;
	in->extent_root = get64(buf, o);   o += 8;
	in->csum_type = get8(buf, o);      o += 1;
	in->compress_type = get8(buf, o);  o += 1;
	in->enc_type = get8(buf, o);
	if (in->ino == 0)
		return LAXFS_EBADFMT;
	return LAXFS_OK;
}

/* ---- extent value (DESIGN.md 6.6) ---- */

int laxfs_extent_encode(const struct laxfs_extent_val *e, uint8_t *buf, size_t len)
{
	if (!e || !buf || len < LAXFS_EXTENT_VAL_SIZE)
		return LAXFS_EINVAL;
	put64(buf, 0, e->phys_block);
	put32(buf, 8, e->length_blocks);
	put32(buf, 12, e->flags);
	return LAXFS_OK;
}

int laxfs_extent_decode(const uint8_t *buf, size_t len, struct laxfs_extent_val *e)
{
	if (!buf || !e || len < LAXFS_EXTENT_VAL_SIZE)
		return LAXFS_EINVAL;
	e->phys_block = get64(buf, 0);
	e->length_blocks = get32(buf, 8);
	e->flags = get32(buf, 12);
	if (e->length_blocks == 0 || e->length_blocks > LAXFS_EXTENT_MAX_BLOCKS)
		return LAXFS_EBADFMT;
	if (e->flags & ~LAXFS_EXT_KNOWN_FLAGS)
		return LAXFS_EBADFMT;
	return LAXFS_OK;
}

/* ---- log record (DESIGN.md 8.2) ---- */

#define LH_MAGIC 0
#define LH_CRC   4
#define LH_SEQ   8
#define LH_GEN   16
#define LH_TYPE  24
#define LH_LEN   28

int laxfs_log_encode(const struct laxfs_log_hdr *h, const uint8_t *payload,
		     uint8_t *buf, size_t buf_len, size_t *out_len)
{
	size_t total;

	if (!h || !buf || (h->len && !payload))
		return LAXFS_EINVAL;
	if ((size_t)h->len > buf_len || buf_len - h->len < LAXFS_LOG_HDR_SIZE)
		return LAXFS_ENOSPC;
	total = LAXFS_LOG_HDR_SIZE + h->len;
	put32(buf, LH_MAGIC, LAXFS_LOG_MAGIC);
	put64(buf, LH_SEQ, h->seq);
	put64(buf, LH_GEN, h->generation);
	put32(buf, LH_TYPE, h->type);
	put32(buf, LH_LEN, h->len);
	if (h->len)
		memcpy(buf + LAXFS_LOG_HDR_SIZE, payload, h->len);
	put32(buf, LH_CRC, crc_skipping(buf, total, LH_CRC));
	if (out_len)
		*out_len = total;
	return LAXFS_OK;
}

int laxfs_log_decode(const uint8_t *buf, size_t buf_len, struct laxfs_log_hdr *h,
		     const uint8_t **payload, size_t *out_len)
{
	uint32_t len, type;
	size_t total;

	if (!buf || !h || !payload || !out_len)
		return LAXFS_EINVAL;
	if (buf_len < LAXFS_LOG_HDR_SIZE)
		return LAXFS_EBADFMT;
	if (get32(buf, LH_MAGIC) != LAXFS_LOG_MAGIC)
		return LAXFS_EBADFMT;
	len = get32(buf, LH_LEN);
	if (len > buf_len - LAXFS_LOG_HDR_SIZE)
		return LAXFS_EBADFMT;	/* torn tail: payload runs past the buffer */
	total = LAXFS_LOG_HDR_SIZE + len;
	if (get32(buf, LH_CRC) != crc_skipping(buf, total, LH_CRC))
		return LAXFS_EBADFMT;
	type = get32(buf, LH_TYPE);
	if (type < LAXFS_LOG_INODE || type > LAXFS_LOG_COMMIT)
		return LAXFS_EBADFMT;
	h->seq = get64(buf, LH_SEQ);
	h->generation = get64(buf, LH_GEN);
	h->type = type;
	h->len = len;
	*payload = buf + LAXFS_LOG_HDR_SIZE;
	*out_len = total;
	return LAXFS_OK;
}
