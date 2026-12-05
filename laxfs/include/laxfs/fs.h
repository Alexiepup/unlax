/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fs.h - read-only access to a LaxFS volume (version 0).
 *
 * Version 0 is a read-only layout written in one pass by the host tool
 * (host/laxfs_mkfs.c). It differs from DESIGN.md in these ways, each of
 * which later phases replace:
 *
 *   - One tree holds the whole filesystem (tree.h), not a tree of trees.
 *   - The journal is empty and there is no allocator state; data starts at
 *     2 MiB, right after the superblock ring at 1 MiB.
 *   - Directory entries are keyed by a 64-bit FNV-1a hash of the name, not
 *     a keyed SipHash. A name collision inside one directory is refused at
 *     build time.
 *   - Extents start on 128 MiB boundaries, so the extent holding a byte is
 *     found by an exact key lookup. Holes are not stored.
 *   - Symbolic links are not stored: the builder copies their targets.
 *
 * The volume starts at byte 0 of the device it is given. Everything else is
 * read through struct laxfs_dev, so the same code runs on the host and in
 * the kernel.
 */
#ifndef LAXFS_FS_H
#define LAXFS_FS_H

#include <stddef.h>
#include <stdint.h>
#include <laxfs/format.h>
#include <laxfs/tree.h>

#define LAXFS_ROOT_INO       1
#define LAXFS_SB_RING_OFFSET (1u << 20)      /* superblock ring, DESIGN 5 */
#define LAXFS_DATA_START     (2u << 20)      /* first byte the builder uses */
#define LAXFS_NAME_MAX       255

/* File type bits, as in st_mode, and the matching d_type values. */
#define LAXFS_S_IFMT         0170000u
#define LAXFS_S_IFDIR        0040000u
#define LAXFS_S_IFREG        0100000u
#define LAXFS_DT_DIR         4
#define LAXFS_DT_REG         8

/* Scratch memory a mount needs: one node per tree level, and one block for
 * superblock slots. The caller provides it and keeps it while mounted. */
#define LAXFS_SCRATCH_SIZE   (LAXFS_MAX_DEPTH * LAXFS_NODE_SIZE + LAXFS_BLOCK_SIZE)

struct laxfs_fs {
	struct laxfs_dev dev;
	struct laxfs_super sb;
	uint64_t root;                 /* address of the tree's root node */
	uint8_t *scratch;
	struct laxfs_cursor cur;
};

struct laxfs_dirent {
	uint64_t ino;
	uint8_t type;                  /* LAXFS_DT_* */
	uint8_t namelen;
	char name[LAXFS_NAME_MAX + 1];
};

/* 64-bit FNV-1a hash of a name; the directory key offset. */
uint64_t laxfs_name_hash(const char *name, size_t len);

/*
 * Directory item value: ino (8 bytes), d_type (1), name length (1), name.
 * Encoding writes 10 + len bytes to buf, which must hold that many.
 */
size_t laxfs_dirval_encode(uint64_t ino, uint8_t type, const char *name,
			   size_t len, uint8_t *buf);
int laxfs_dirval_decode(const uint8_t *buf, size_t len, uint64_t *ino,
			uint8_t *type, const char **name, size_t *namelen);

/*
 * Mount: read every superblock slot and use the valid one with the highest
 * generation. scratch must be LAXFS_SCRATCH_SIZE bytes and stays owned by
 * the caller while fs is in use.
 */
int laxfs_mount(struct laxfs_fs *fs, const struct laxfs_dev *dev, uint8_t *scratch);

/* Inode record of ino. Returns LAXFS_ENOENT if there is no such inode. */
int laxfs_stat(struct laxfs_fs *fs, uint64_t ino, struct laxfs_inode *out);

/* Find name (len bytes, no slash) in directory dir. */
int laxfs_lookup(struct laxfs_fs *fs, uint64_t dir, const char *name, size_t len,
		 uint64_t *ino, uint8_t *type);

/*
 * Resolve an absolute path from the root. "." components are skipped;
 * ".." is refused, because version 0 stores no parent links.
 */
int laxfs_resolve(struct laxfs_fs *fs, const char *path, uint64_t *ino);

/*
 * Read up to len bytes of file ino starting at off. *got is the number of
 * bytes returned, which is zero at or past the end of the file.
 */
int laxfs_read_file(struct laxfs_fs *fs, uint64_t ino, uint64_t off,
		    void *buf, size_t len, size_t *got);

/*
 * List directory dir. *cookie starts at 0 and is advanced by each call.
 * Returns LAXFS_OK with an entry, or LAXFS_ENOENT at the end.
 */
int laxfs_readdir(struct laxfs_fs *fs, uint64_t dir, uint64_t *cookie,
		  struct laxfs_dirent *ent);

#endif
