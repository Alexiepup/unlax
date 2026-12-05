// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * fs.c - read-only LaxFS volume access (fs.h).
 *
 * Every lookup goes through the tree cursor. Values returned by the cursor
 * point into the caller's scratch memory, so each one is copied out before
 * the next tree operation.
 */
#include <laxfs/port.h>
#include <laxfs/fs.h>

#define PATH_MAX_LEN 4096
#define DIRVAL_FIXED 10

static uint64_t rd64(const uint8_t *p)
{
	uint64_t v = 0;

	for (int i = 7; i >= 0; i--)
		v = (v << 8) | p[i];
	return v;
}

static void wr64(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

uint64_t laxfs_name_hash(const char *name, size_t len)
{
	uint64_t h = 0xcbf29ce484222325ull;

	for (size_t i = 0; i < len; i++) {
		h ^= (uint8_t)name[i];
		h *= 0x100000001b3ull;
	}
	return h;
}

size_t laxfs_dirval_encode(uint64_t ino, uint8_t type, const char *name,
			   size_t len, uint8_t *buf)
{
	wr64(buf, ino);
	buf[8] = type;
	buf[9] = (uint8_t)len;
	memcpy(buf + DIRVAL_FIXED, name, len);
	return DIRVAL_FIXED + len;
}

int laxfs_dirval_decode(const uint8_t *buf, size_t len, uint64_t *ino,
			uint8_t *type, const char **name, size_t *namelen)
{
	size_t nl;

	if (len < DIRVAL_FIXED)
		return LAXFS_EBADFMT;
	nl = buf[9];
	if (nl == 0 || nl > LAXFS_NAME_MAX || len != DIRVAL_FIXED + nl)
		return LAXFS_EBADFMT;
	*ino = rd64(buf);
	*type = buf[8];
	*name = (const char *)(buf + DIRVAL_FIXED);
	*namelen = nl;
	return LAXFS_OK;
}

int laxfs_mount(struct laxfs_fs *fs, const struct laxfs_dev *dev, uint8_t *scratch)
{
	uint8_t *slot;
	int found = 0;
	uint64_t best_gen = 0;

	if (!fs || !dev || !dev->read || !scratch)
		return LAXFS_EINVAL;
	fs->dev = *dev;
	fs->scratch = scratch;
	slot = scratch + (size_t)LAXFS_MAX_DEPTH * LAXFS_NODE_SIZE;

	/* Pick the intact slot with the highest generation. An unreadable slot
	 * is an I/O error; a damaged one is skipped, as the ring is designed. */
	for (unsigned i = 0; i < LAXFS_SB_RING_SLOTS; i++) {
		struct laxfs_super sb;
		int ret = dev->read(dev->ctx,
				    LAXFS_SB_RING_OFFSET + (uint64_t)i * LAXFS_SB_SLOT_SIZE,
				    slot, LAXFS_SB_SLOT_SIZE);

		if (ret)
			return ret;
		ret = laxfs_super_decode(slot, &sb);
		if (ret == LAXFS_EBADFMT)
			continue;
		if (ret)
			return ret;
		if (!found || sb.generation > best_gen) {
			found = 1;
			best_gen = sb.generation;
			fs->sb = sb;
		}
	}
	if (!found)
		return LAXFS_EBADFMT;
	fs->root = fs->sb.root_tree_addr;
	laxfs_cursor_init(&fs->cur, &fs->dev, scratch);
	return LAXFS_OK;
}

int laxfs_stat(struct laxfs_fs *fs, uint64_t ino, struct laxfs_inode *out)
{
	struct laxfs_key k = { ino, LAXFS_IT_INODE, 0 };
	const uint8_t *v;
	size_t vl;
	int ret;

	if (!fs || !out)
		return LAXFS_EINVAL;
	ret = laxfs_tree_find(&fs->cur, fs->root, &k, &v, &vl);
	if (ret)
		return ret;
	return laxfs_inode_decode(v, vl, out);
}

int laxfs_lookup(struct laxfs_fs *fs, uint64_t dir, const char *name, size_t len,
		 uint64_t *ino, uint8_t *type)
{
	struct laxfs_key k;
	const uint8_t *v;
	size_t vl;
	uint64_t found;
	uint8_t t;
	const char *en;
	size_t enl;
	int ret;

	if (!fs || !name || !ino || !type || len == 0 || len > LAXFS_NAME_MAX)
		return LAXFS_EINVAL;
	k.ino = dir;
	k.type = LAXFS_IT_DIR;
	k.offset = laxfs_name_hash(name, len);
	ret = laxfs_tree_find(&fs->cur, fs->root, &k, &v, &vl);
	if (ret)
		return ret;
	ret = laxfs_dirval_decode(v, vl, &found, &t, &en, &enl);
	if (ret)
		return ret;
	if (enl != len || memcmp(en, name, len) != 0)
		return LAXFS_ENOENT;
	*ino = found;
	*type = t;
	return LAXFS_OK;
}

int laxfs_resolve(struct laxfs_fs *fs, const char *path, uint64_t *ino)
{
	const char *p = path;
	uint64_t cur = LAXFS_ROOT_INO;
	int is_dir = 1;
	size_t total = 0;

	if (!fs || !path || !ino || path[0] != '/')
		return LAXFS_EINVAL;
	for (const char *q = path; *q; q++)
		total++;
	if (total > PATH_MAX_LEN)
		return LAXFS_EINVAL;

	while (*p) {
		const char *s;
		size_t n;
		uint8_t t;
		int ret;

		while (*p == '/')
			p++;
		if (!*p)
			break;
		s = p;
		while (*p && *p != '/')
			p++;
		n = (size_t)(p - s);
		if (n == 1 && s[0] == '.')
			continue;
		if (n == 2 && s[0] == '.' && s[1] == '.')
			return LAXFS_EINVAL;
		if (!is_dir)
			return LAXFS_ENOENT;
		ret = laxfs_lookup(fs, cur, s, n, &cur, &t);
		if (ret)
			return ret;
		is_dir = t == LAXFS_DT_DIR;
	}
	*ino = cur;
	return LAXFS_OK;
}

int laxfs_read_file(struct laxfs_fs *fs, uint64_t ino, uint64_t off,
		    void *buf, size_t len, size_t *got)
{
	struct laxfs_inode in;
	uint8_t *dst = buf;
	uint64_t pos, end;
	size_t n = 0;
	int ret;

	if (!fs || (len && !buf) || !got)
		return LAXFS_EINVAL;
	*got = 0;
	ret = laxfs_stat(fs, ino, &in);
	if (ret)
		return ret;
	if (off >= in.size)
		return LAXFS_OK;
	end = off + len > in.size || off + len < off ? in.size : off + len;

	for (pos = off; pos < end; ) {
		const uint64_t span = (uint64_t)LAXFS_EXTENT_MAX_BLOCKS * LAXFS_BLOCK_SIZE;
		const uint64_t base = pos - pos % span;
		struct laxfs_key k = { ino, LAXFS_IT_EXTENT, base };
		struct laxfs_extent_val e;
		const uint8_t *v;
		size_t vl;
		uint64_t inside, avail, chunk;

		ret = laxfs_tree_find(&fs->cur, fs->root, &k, &v, &vl);
		if (ret == LAXFS_ENOENT)
			return LAXFS_EBADFMT;     /* version 0 stores no holes */
		if (ret)
			return ret;
		ret = laxfs_extent_decode(v, vl, &e);
		if (ret)
			return ret;

		inside = pos - base;
		avail = (uint64_t)e.length_blocks * LAXFS_BLOCK_SIZE;
		if (inside >= avail)
			return LAXFS_EBADFMT;
		chunk = end - pos < avail - inside ? end - pos : avail - inside;
		ret = fs->dev.read(fs->dev.ctx,
				   (uint64_t)e.phys_block * LAXFS_BLOCK_SIZE + inside,
				   dst + n, (size_t)chunk);
		if (ret)
			return ret;
		n += (size_t)chunk;
		pos += chunk;
	}
	*got = n;
	return LAXFS_OK;
}

int laxfs_readdir(struct laxfs_fs *fs, uint64_t dir, uint64_t *cookie,
		  struct laxfs_dirent *ent)
{
	struct laxfs_key k, found;
	const uint8_t *v;
	size_t vl;
	const char *name;
	size_t nl;
	int ret;

	if (!fs || !cookie || !ent)
		return LAXFS_EINVAL;
	k.ino = dir;
	k.type = LAXFS_IT_DIR;
	k.offset = *cookie;
	ret = laxfs_cursor_seek(&fs->cur, fs->root, &k);
	if (ret)
		return ret;
	if (!fs->cur.valid)
		return LAXFS_ENOENT;
	ret = laxfs_cursor_item(&fs->cur, &found, &v, &vl);
	if (ret)
		return ret;
	if (found.ino != dir || found.type != LAXFS_IT_DIR)
		return LAXFS_ENOENT;
	ret = laxfs_dirval_decode(v, vl, &ent->ino, &ent->type, &name, &nl);
	if (ret)
		return ret;
	memcpy(ent->name, name, nl);
	ent->name[nl] = '\0';
	ent->namelen = (uint8_t)nl;
	*cookie = found.offset + 1;
	return LAXFS_OK;
}
