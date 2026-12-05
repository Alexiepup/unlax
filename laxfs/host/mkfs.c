// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * mkfs.c - build a version 0 LaxFS volume (mkfs.h).
 *
 * Regular files are copied first, into extents of 128 MiB at a time, with
 * each extent contiguous on the image. Then every inode, directory entry and
 * extent becomes an item, the items are sorted and built into one tree, and
 * the superblock is written last, in ring slot 0.
 */
#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <laxfs/fs.h>
#include <laxfs/format.h>
#include <laxfs/tree.h>
#include "mkfs.h"
#include "tree_build.h"

#define COPY_CHUNK (1u << 20)
#define MAX_DEPTH  64

struct item {
	struct laxfs_item_in in;
	uint8_t *val;               /* owned copy of the value */
};

struct mk {
	int img;                    /* the image file descriptor */
	uint64_t next;              /* next free byte on the image */
	uint64_t next_ino;
	struct item *items;
	size_t n, cap;
	struct lx_mkfs_stats *st;
};

static void warn(const char *what, const char *path)
{
	fprintf(stderr, "laxfs-mkfs: %s: %s\n", path, what);
}

static int write_all(int fd, const void *buf, size_t len, uint64_t off)
{
	const uint8_t *p = buf;

	while (len) {
		ssize_t w = pwrite(fd, p, len, (off_t)off);

		if (w <= 0)
			return -1;
		p += w;
		off += (uint64_t)w;
		len -= (size_t)w;
	}
	return 0;
}

/* Take ownership of val (len bytes) as the value of an item with key. */
static int add_item(struct mk *m, const struct laxfs_key *key, uint8_t *val,
		    uint16_t len)
{
	struct item *it;

	if (m->n == m->cap) {
		size_t cap = m->cap ? m->cap * 2 : 1024;
		struct item *grown = realloc(m->items, cap * sizeof(*grown));

		if (!grown) {
			free(val);
			return -1;
		}
		m->items = grown;
		m->cap = cap;
	}
	it = &m->items[m->n++];
	it->in.key = *key;
	it->in.val = val;
	it->in.vlen = len;
	it->val = val;
	return 0;
}

static uint64_t align_up(uint64_t v, uint64_t a)
{
	return (v + a - 1) / a * a;
}

/* Reserve len bytes on the image, starting on a block boundary. */
static uint64_t reserve(struct mk *m, uint64_t len)
{
	uint64_t at = align_up(m->next, LAXFS_BLOCK_SIZE);

	m->next = at + len;
	return at;
}

/* Builder callbacks: nodes are reserved and written in the same way. */
static uint64_t build_alloc(void *ctx, size_t len)
{
	return reserve(ctx, len);
}

static int build_write(void *ctx, uint64_t addr, const void *buf, size_t len)
{
	struct mk *m = ctx;

	return write_all(m->img, buf, len, addr) ? LAXFS_EIO : LAXFS_OK;
}

static int add_inode(struct mk *m, uint64_t ino, const struct stat *st,
		     uint64_t size)
{
	struct laxfs_inode in;
	struct laxfs_key key = { ino, LAXFS_IT_INODE, 0 };
	uint8_t *val = malloc(LAXFS_INODE_SIZE);

	if (!val)
		return -1;
	memset(&in, 0, sizeof(in));
	in.ino = ino;
	in.mode = (st->st_mode & 07777u) |
		  (S_ISDIR(st->st_mode) ? LAXFS_S_IFDIR : LAXFS_S_IFREG);
	in.uid = st->st_uid;
	in.gid = st->st_gid;
	in.nlink = (uint32_t)st->st_nlink;
	in.size = size;
	in.blocks = align_up(size, LAXFS_BLOCK_SIZE) / LAXFS_BLOCK_SIZE;
	in.atime_s = (uint64_t)st->st_atim.tv_sec;
	in.mtime_s = (uint64_t)st->st_mtim.tv_sec;
	in.ctime_s = (uint64_t)st->st_ctim.tv_sec;
	in.btime_s = (uint64_t)st->st_ctim.tv_sec;
	in.atime_ns = (uint32_t)st->st_atim.tv_nsec;
	in.mtime_ns = (uint32_t)st->st_mtim.tv_nsec;
	in.ctime_ns = (uint32_t)st->st_ctim.tv_nsec;
	in.btime_ns = (uint32_t)st->st_ctim.tv_nsec;
	in.generation = 1;
	if (laxfs_inode_encode(&in, val, LAXFS_INODE_SIZE) != LAXFS_OK) {
		free(val);
		return -1;
	}
	m->st->inodes++;
	return add_item(m, &key, val, LAXFS_INODE_SIZE);
}

static int add_dirent(struct mk *m, uint64_t dir, const char *name,
		      uint64_t ino, uint8_t dtype)
{
	size_t nl = strlen(name);
	struct laxfs_key key;
	uint8_t *val;

	if (nl == 0 || nl > LAXFS_NAME_MAX) {
		warn("name too long for LaxFS", name);
		return -1;
	}
	val = malloc(nl + 10);
	if (!val)
		return -1;
	laxfs_dirval_encode(ino, dtype, name, nl, val);
	key.ino = dir;
	key.type = LAXFS_IT_DIR;
	key.offset = laxfs_name_hash(name, nl);
	return add_item(m, &key, val, (uint16_t)(nl + 10));
}

/* Copy a regular file onto the image as one extent per 128 MiB. */
static int copy_file(struct mk *m, const char *path, uint64_t ino, uint64_t size)
{
	const uint64_t span = (uint64_t)LAXFS_EXTENT_MAX_BLOCKS * LAXFS_BLOCK_SIZE;
	uint8_t *buf;
	int in, ret = 0;

	in = open(path, O_RDONLY);
	if (in < 0) {
		warn(strerror(errno), path);
		return -1;
	}
	buf = malloc(COPY_CHUNK);
	if (!buf) {
		close(in);
		return -1;
	}
	for (uint64_t off = 0; off < size && !ret; off += span) {
		uint64_t len = size - off < span ? size - off : span;
		uint64_t blocks = align_up(len, LAXFS_BLOCK_SIZE) / LAXFS_BLOCK_SIZE;
		uint64_t phys = reserve(m, blocks * LAXFS_BLOCK_SIZE);
		struct laxfs_extent_val e;
		struct laxfs_key key = { ino, LAXFS_IT_EXTENT, off };
		uint8_t *val;

		for (uint64_t done = 0; done < len && !ret; ) {
			size_t want = len - done < COPY_CHUNK ? (size_t)(len - done) : COPY_CHUNK;
			ssize_t got = read(in, buf, want);

			if (got <= 0) {
				warn("file changed while copying", path);
				ret = -1;
				break;
			}
			if (write_all(m->img, buf, (size_t)got, phys + done)) {
				warn(strerror(errno), path);
				ret = -1;
				break;
			}
			done += (uint64_t)got;
		}
		if (ret)
			break;

		val = malloc(LAXFS_EXTENT_VAL_SIZE);
		if (!val) {
			ret = -1;
			break;
		}
		e.phys_block = phys / LAXFS_BLOCK_SIZE;
		e.length_blocks = (uint32_t)blocks;
		e.flags = 0;
		laxfs_extent_encode(&e, val, LAXFS_EXTENT_VAL_SIZE);
		if (add_item(m, &key, val, LAXFS_EXTENT_VAL_SIZE))
			ret = -1;
	}
	free(buf);
	close(in);
	m->st->data_bytes += size;
	return ret;
}

static int cmp_names(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Add every entry of the directory at path, which has inode dir_ino. */
static int walk(struct mk *m, const char *path, uint64_t dir_ino, unsigned depth)
{
	DIR *d;
	struct dirent *de;
	char **names = NULL;
	size_t nn = 0, cap = 0;
	int ret = 0;

	if (depth > MAX_DEPTH) {
		warn("directories nested too deeply (symbolic link loop?)", path);
		return -1;
	}
	d = opendir(path);
	if (!d) {
		warn(strerror(errno), path);
		return -1;
	}
	while ((de = readdir(d)) != NULL) {
		char *dup;

		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (nn == cap) {
			size_t nc = cap ? cap * 2 : 64;
			char **grown = realloc(names, nc * sizeof(*names));

			if (!grown) {
				ret = -1;
				break;
			}
			names = grown;
			cap = nc;
		}
		dup = strdup(de->d_name);
		if (!dup) {
			ret = -1;
			break;
		}
		names[nn++] = dup;
	}
	closedir(d);
	if (ret)
		goto out;
	qsort(names, nn, sizeof(*names), cmp_names);

	for (size_t i = 0; i < nn && !ret; i++) {
		char full[4096];
		struct stat st;
		uint64_t ino;

		if (snprintf(full, sizeof(full), "%s/%s", path, names[i]) >=
		    (int)sizeof(full)) {
			warn("path too long", path);
			ret = -1;
			break;
		}
		if (stat(full, &st)) {
			warn(strerror(errno), full);
			continue;
		}
		if (S_ISDIR(st.st_mode)) {
			ino = m->next_ino++;
			ret = add_inode(m, ino, &st, 0);
			if (!ret)
				ret = add_dirent(m, dir_ino, names[i], ino, LAXFS_DT_DIR);
			if (!ret)
				ret = walk(m, full, ino, depth + 1);
		} else if (S_ISREG(st.st_mode)) {
			ino = m->next_ino++;
			ret = add_inode(m, ino, &st, (uint64_t)st.st_size);
			if (!ret)
				ret = copy_file(m, full, ino, (uint64_t)st.st_size);
			if (!ret)
				ret = add_dirent(m, dir_ino, names[i], ino, LAXFS_DT_REG);
		} else {
			warn("special file skipped", full);
		}
	}
out:
	for (size_t i = 0; i < nn; i++)
		free(names[i]);
	free(names);
	return ret;
}

static int cmp_items(const void *a, const void *b)
{
	return laxfs_key_cmp(&((const struct item *)a)->in.key,
			     &((const struct item *)b)->in.key);
}

static int write_superblock(struct mk *m, uint64_t root, const char *label,
			    uint64_t total_blocks)
{
	struct laxfs_super sb;
	uint8_t slot[LAXFS_SB_SLOT_SIZE];

	memset(&sb, 0, sizeof(sb));
	sb.version_major = 0;
	sb.version_minor = 1;
	sb.generation = 1;
	sb.total_blocks = total_blocks;
	sb.block_shift = LAXFS_BLOCK_SHIFT;
	sb.node_shift = LAXFS_NODE_SHIFT;
	sb.segment_shift = LAXFS_SEGMENT_SHIFT;
	sb.ag_count = 1;
	sb.mode = LAXFS_MODE_CONVENTIONAL;
	sb.root_tree_addr = root;
	if (label)
		strncpy((char *)sb.label, label, LAXFS_LABEL_LEN - 1);
	if (laxfs_super_encode(&sb, slot) != LAXFS_OK)
		return -1;
	return write_all(m->img, slot, sizeof(slot), LAXFS_SB_RING_OFFSET) ? -1 : 0;
}

int lx_mkfs(const char *src, const char *image, const char *label,
	    struct lx_mkfs_stats *st)
{
	struct mk m;
	struct stat rst;
	struct laxfs_builder b;
	struct laxfs_item_in *ins = NULL;
	uint64_t root = 0, total;
	int ret = -1;

	memset(&m, 0, sizeof(m));
	memset(st, 0, sizeof(*st));
	m.st = st;
	m.next = LAXFS_DATA_START;
	m.next_ino = LAXFS_ROOT_INO + 1;

	if (stat(src, &rst) || !S_ISDIR(rst.st_mode)) {
		warn("not a directory", src);
		return -1;
	}
	m.img = open(image, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (m.img < 0) {
		warn(strerror(errno), image);
		return -1;
	}

	if (add_inode(&m, LAXFS_ROOT_INO, &rst, 0) || walk(&m, src, LAXFS_ROOT_INO, 0))
		goto out;

	qsort(m.items, m.n, sizeof(*m.items), cmp_items);
	for (size_t i = 1; i < m.n; i++) {
		if (laxfs_key_cmp(&m.items[i - 1].in.key, &m.items[i].in.key) == 0) {
			warn("two names in one directory have the same hash", image);
			goto out;
		}
	}

	ins = malloc((m.n ? m.n : 1) * sizeof(*ins));
	if (!ins)
		goto out;
	for (size_t i = 0; i < m.n; i++)
		ins[i] = m.items[i].in;

	b.ctx = &m;
	b.alloc = build_alloc;
	b.write = build_write;
	b.tree_id = 1;
	b.generation = 1;
	memset(b.fsid, 0, sizeof(b.fsid));
	for (int i = 0; label && label[i] && i < LAXFS_FSID_LEN; i++)
		b.fsid[i] = (uint8_t)label[i];

	if (laxfs_tree_build(&b, ins, m.n, &root) != LAXFS_OK) {
		warn("could not build the tree", image);
		goto out;
	}

	total = align_up(m.next, LAXFS_BLOCK_SIZE) / LAXFS_BLOCK_SIZE;
	if (ftruncate(m.img, (off_t)(total * LAXFS_BLOCK_SIZE)) ||
	    write_superblock(&m, root, label, total)) {
		warn("could not finish the image", image);
		goto out;
	}
	st->image_bytes = total * LAXFS_BLOCK_SIZE;
	ret = 0;
out:
	free(ins);
	for (size_t i = 0; i < m.n; i++)
		free(m.items[i].val);
	free(m.items);
	close(m.img);
	return ret;
}
