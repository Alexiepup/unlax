// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * tree.c - B-tree node encoding and the read cursor (tree.h, DESIGN.md 6.1).
 *
 * The cursor keeps one node per level on the path to its current item. It
 * reads every node through the device callback and checks each node's
 * magic, CRC, level and address before using it.
 */
#include <laxfs/port.h>
#include <laxfs/tree.h>

/* Little-endian field access, as in format.c. */
static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
	return rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

static void wr64(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

int laxfs_key_cmp(const struct laxfs_key *a, const struct laxfs_key *b)
{
	if (a->ino != b->ino)
		return a->ino < b->ino ? -1 : 1;
	if (a->type != b->type)
		return a->type < b->type ? -1 : 1;
	if (a->offset != b->offset)
		return a->offset < b->offset ? -1 : 1;
	return 0;
}

size_t laxfs_node_used(unsigned n, size_t value_bytes)
{
	return LAXFS_NODE_HDR_SIZE + (size_t)n * LAXFS_SLOT_SIZE + value_bytes;
}

int laxfs_node_put(uint8_t *node, size_t node_len, struct laxfs_node_hdr *h,
		   const struct laxfs_key *keys, const uint8_t *const *vals,
		   const uint16_t *vlens, unsigned n)
{
	size_t value_bytes = 0, voff;
	int ret;

	if (!node || !h || node_len != LAXFS_NODE_SIZE || n > 0xffffu)
		return LAXFS_EINVAL;
	if (n && (!keys || !vals || !vlens))
		return LAXFS_EINVAL;
	for (unsigned i = 0; i < n; i++)
		value_bytes += vlens[i];
	if (laxfs_node_used(n, value_bytes) > node_len)
		return LAXFS_ENOSPC;

	memset(node, 0, node_len);
	h->nritems = (uint16_t)n;
	ret = laxfs_node_hdr_encode(h, node, node_len);
	if (ret)
		return ret;

	voff = node_len;
	for (unsigned i = 0; i < n; i++) {
		uint8_t *s = node + LAXFS_NODE_HDR_SIZE + (size_t)i * LAXFS_SLOT_SIZE;

		voff -= vlens[i];
		if (vlens[i])
			memcpy(node + voff, vals[i], vlens[i]);
		wr64(s, keys[i].ino);
		wr32(s + 8, keys[i].type);
		wr64(s + 12, keys[i].offset);
		wr16(s + 20, (uint16_t)voff);
		wr16(s + 22, vlens[i]);
	}
	return laxfs_node_seal(node, node_len);
}

int laxfs_node_item(const uint8_t *node, size_t node_len, unsigned i,
		    struct laxfs_key *key, const uint8_t **val, size_t *vlen)
{
	struct laxfs_node_hdr h;
	const uint8_t *s;
	size_t voff, vl, slots_end;
	int ret;

	if (!node || !key || !val || !vlen || node_len != LAXFS_NODE_SIZE)
		return LAXFS_EINVAL;
	ret = laxfs_node_hdr_decode(node, node_len, &h);
	if (ret)
		return ret;
	if (i >= h.nritems)
		return LAXFS_EINVAL;

	slots_end = LAXFS_NODE_HDR_SIZE + (size_t)h.nritems * LAXFS_SLOT_SIZE;
	s = node + LAXFS_NODE_HDR_SIZE + (size_t)i * LAXFS_SLOT_SIZE;
	voff = rd16(s + 20);
	vl = rd16(s + 22);
	if (voff < slots_end || voff + vl > node_len)
		return LAXFS_EBADFMT;

	key->ino = rd64(s);
	key->type = rd32(s + 8);
	key->offset = rd64(s + 12);
	*val = node + voff;
	*vlen = vl;
	return LAXFS_OK;
}

/* ---- cursor ---- */

static uint8_t *level_buf(const struct laxfs_cursor *c, int level)
{
	return c->bufs + (size_t)level * LAXFS_NODE_SIZE;
}

void laxfs_cursor_init(struct laxfs_cursor *c, const struct laxfs_dev *dev,
		       uint8_t *bufs)
{
	c->dev = dev;
	c->bufs = bufs;
	c->top = 0;
	c->valid = 0;
	for (int i = 0; i < LAXFS_MAX_DEPTH; i++) {
		c->pos[i] = 0;
		c->nr[i] = 0;
	}
}

/* Read and check one node into node. Returns its level and item count. */
static int read_node(const struct laxfs_cursor *c, uint8_t *node, uint64_t addr,
		     int *level, unsigned *nr)
{
	struct laxfs_node_hdr h;
	int ret;

	ret = c->dev->read(c->dev->ctx, addr, node, LAXFS_NODE_SIZE);
	if (ret)
		return ret;
	ret = laxfs_node_verify(node, LAXFS_NODE_SIZE);
	if (ret)
		return ret;
	ret = laxfs_node_hdr_decode(node, LAXFS_NODE_SIZE, &h);
	if (ret)
		return ret;
	if (h.logical_addr != addr || h.level >= LAXFS_MAX_DEPTH)
		return LAXFS_EBADFMT;
	*level = h.level;
	*nr = h.nritems;
	return LAXFS_OK;
}

/* Read the node at addr into its level's buffer; it must be at that level. */
static int load(struct laxfs_cursor *c, int level, uint64_t addr)
{
	int got;
	int ret = read_node(c, level_buf(c, level), addr, &got, &c->nr[level]);

	if (ret)
		return ret;
	return got == level ? LAXFS_OK : LAXFS_EBADFMT;
}

static int child_addr(const struct laxfs_cursor *c, int level, unsigned i,
		      uint64_t *addr)
{
	struct laxfs_key k;
	const uint8_t *v;
	size_t vl;
	int ret = laxfs_node_item(level_buf(c, level), LAXFS_NODE_SIZE, i,
				  &k, &v, &vl);

	if (ret)
		return ret;
	if (vl != LAXFS_CHILD_VAL_SIZE)
		return LAXFS_EBADFMT;
	*addr = rd64(v);
	return LAXFS_OK;
}

/*
 * Binary search in the node at level. In a leaf, return the first index
 * whose key is not less than key. In an internal node, return the last
 * index whose key is not greater than key, or 0 if every key is greater.
 */
static int search(const struct laxfs_cursor *c, int level, unsigned n,
		  const struct laxfs_key *key, unsigned *out)
{
	int leaf = level == 0;
	unsigned lo = 0, hi = n;

	while (lo < hi) {
		unsigned mid = lo + (hi - lo) / 2;
		struct laxfs_key k;
		const uint8_t *v;
		size_t vl;
		int ret, cmp;

		ret = laxfs_node_item(level_buf(c, level), LAXFS_NODE_SIZE, mid,
				      &k, &v, &vl);
		if (ret)
			return ret;
		cmp = laxfs_key_cmp(&k, key);
		/* Leaf: move right while key < target. Internal: move right
		 * while key <= target, so lo ends after the last such child. */
		if (leaf ? cmp < 0 : cmp <= 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (leaf)
		*out = lo;
	else
		*out = lo ? lo - 1 : 0;
	return LAXFS_OK;
}

/*
 * Move to the item after the current one. Climb from level l to the first
 * level with a following slot, step there, and walk down the leftmost
 * path to a leaf item. Leaves the cursor invalid at the end of the tree.
 */
static int climb(struct laxfs_cursor *c, int l)
{
	int ret;

	while (l <= c->top && c->pos[l] + 1 >= c->nr[l])
		l++;
	if (l > c->top) {
		c->valid = 0;
		return LAXFS_OK;
	}
	c->pos[l]++;
	for (int k = l; k > 0; k--) {
		uint64_t addr;

		ret = child_addr(c, k, c->pos[k], &addr);
		if (ret)
			return ret;
		ret = load(c, k - 1, addr);
		if (ret)
			return ret;
		c->pos[k - 1] = 0;
	}
	c->valid = 1;
	return LAXFS_OK;
}

int laxfs_cursor_seek(struct laxfs_cursor *c, uint64_t root,
		      const struct laxfs_key *key)
{
	int level, ret;
	unsigned nr;
	uint64_t addr = root;

	c->valid = 0;
	/* Read the root where it lies, then move it to its own level. */
	ret = read_node(c, c->bufs, root, &level, &nr);
	if (ret)
		return ret;
	c->top = level;
	if (level)
		memcpy(level_buf(c, level), c->bufs, LAXFS_NODE_SIZE);
	c->nr[level] = nr;

	for (int l = level; ; l--) {
		unsigned i;

		if (c->nr[l] == 0)
			return LAXFS_OK;          /* empty tree */
		ret = search(c, l, c->nr[l], key, &i);
		if (ret)
			return ret;
		c->pos[l] = i;
		if (l == 0)
			break;
		ret = child_addr(c, l, i, &addr);
		if (ret)
			return ret;
		ret = load(c, l - 1, addr);
		if (ret)
			return ret;
	}
	if (c->pos[0] >= c->nr[0])
		return climb(c, 1);      /* every leaf item is smaller */
	c->valid = 1;
	return LAXFS_OK;
}

int laxfs_cursor_next(struct laxfs_cursor *c)
{
	if (!c->valid)
		return LAXFS_OK;
	return climb(c, 0);
}

int laxfs_cursor_item(const struct laxfs_cursor *c, struct laxfs_key *key,
		      const uint8_t **val, size_t *vlen)
{
	if (!c->valid)
		return LAXFS_EINVAL;
	return laxfs_node_item(level_buf(c, 0), LAXFS_NODE_SIZE, c->pos[0],
			       key, val, vlen);
}

int laxfs_tree_find(struct laxfs_cursor *c, uint64_t root,
		    const struct laxfs_key *key, const uint8_t **val, size_t *vlen)
{
	struct laxfs_key found;
	int ret = laxfs_cursor_seek(c, root, key);

	if (ret)
		return ret;
	if (!c->valid)
		return LAXFS_ENOENT;
	ret = laxfs_cursor_item(c, &found, val, vlen);
	if (ret)
		return ret;
	return laxfs_key_cmp(&found, key) == 0 ? LAXFS_OK : LAXFS_ENOENT;
}
