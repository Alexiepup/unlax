// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * volume.c - LaxFS volumes in the kernel.
 *
 * The filesystem core is in laxfs/ and is linked into the kernel, so that
 * bolts and drivers can reach it through the kernel symbol table (see
 * ulx_volume_* in module.h).  This file is the glue: it turns a registered
 * block device into the read callback the core needs, and maps the core's
 * error codes to the module API's.
 *
 * Volumes are read-only and are never unmounted.  Each mount takes its
 * memory from the page allocator and keeps it for the life of the kernel.
 */
#include <ulx/kernel.h>
#include <ulx/module.h>
#include <laxfs/fs.h>
#include "kern.h"

/* Block reads go through this buffer.  The kernel runs one thing at a time,
 * so one buffer serves every volume.  It is a multiple of every legal sector
 * size (512 to 4096 bytes). */
#define BOUNCE_BYTES 65536u

#define PAGE_BYTES   4096u
#define SCRATCH_PAGES ((LAXFS_SCRATCH_SIZE + PAGE_BYTES - 1) / PAGE_BYTES)

struct ulx_volume {
	struct laxfs_fs fs;
};

/* One mount per device: a second request for a volume gets the same handle. */
#define MAX_VOLUMES 4
static struct {
	struct ulx_block_dev *dev;
	struct ulx_volume *vol;
} mounted[MAX_VOLUMES];
static unsigned nmounted;

static uint8_t bounce[BOUNCE_BYTES];

static int ulx_error(int e)
{
	switch (e) {
	case LAXFS_OK:
		return 0;
	case LAXFS_ENOENT:
		return ULX_ENOENT;
	case LAXFS_EINVAL:
		return ULX_EINVAL;
	case LAXFS_ENOMEM:
		return ULX_ENOMEM;
	default:
		return ULX_EIO;
	}
}

/* Byte-addressed read on a block device, done in whole sectors. */
static int dev_read(void *ctx, uint64_t off, void *buf, size_t len)
{
	struct ulx_block_dev *bd = ctx;
	const uint64_t ss = bd->sector_size;
	uint8_t *dst = buf;

	while (len) {
		uint64_t inside = off % ss;
		size_t chunk = len < BOUNCE_BYTES - ss ? len : BOUNCE_BYTES - ss;
		uint64_t count = (inside + chunk + ss - 1) / ss;

		if (ulx_block_read(bd, off / ss, (uint32_t)count, bounce) < 0)
			return LAXFS_EIO;
		memcpy(dst, bounce + inside, chunk);
		dst += chunk;
		off += chunk;
		len -= chunk;
	}
	return LAXFS_OK;
}

int ulx_volume_mount(const char *block_name, struct ulx_volume **out)
{
	struct ulx_block_dev *bd;
	struct laxfs_dev dev;
	struct ulx_volume *v;
	uint8_t *scratch;
	int rc;

	if (!block_name || !out)
		return ULX_EINVAL;
	bd = ulx_block_lookup(block_name);
	if (!bd)
		return ULX_ENOENT;
	for (unsigned i = 0; i < nmounted; i++) {
		if (mounted[i].dev == bd) {
			*out = mounted[i].vol;
			return 0;
		}
	}
	if (nmounted == MAX_VOLUMES)
		return ULX_ENOMEM;
	v = ulx_alloc_pages(1);
	scratch = ulx_alloc_pages(SCRATCH_PAGES);
	if (!v || !scratch)
		return ULX_ENOMEM;

	dev.ctx = bd;
	dev.read = dev_read;
	rc = laxfs_mount(&v->fs, &dev, scratch);
	if (rc) {
		kwarn("volume: %s is not a LaxFS volume (%d)\n", block_name, rc);
		return ulx_error(rc);
	}
	kinfo("volume: mounted %s, label '%s', %lu blocks\n", block_name,
	      (const char *)v->fs.sb.label, (unsigned long)v->fs.sb.total_blocks);
	mounted[nmounted].dev = bd;
	mounted[nmounted].vol = v;
	nmounted++;
	*out = v;
	return 0;
}

int ulx_volume_resolve(struct ulx_volume *v, const char *path, uint64_t *ino)
{
	if (!v || !path || !ino)
		return ULX_EINVAL;
	return ulx_error(laxfs_resolve(&v->fs, path, ino));
}

int ulx_volume_stat(struct ulx_volume *v, uint64_t ino, uint64_t *size, uint32_t *mode)
{
	struct laxfs_inode in;
	int rc;

	if (!v || !size || !mode)
		return ULX_EINVAL;
	rc = laxfs_stat(&v->fs, ino, &in);
	if (rc)
		return ulx_error(rc);
	*size = in.size;
	*mode = in.mode;
	return 0;
}

int ulx_volume_read(struct ulx_volume *v, uint64_t ino, uint64_t off,
		    void *buf, size_t len, size_t *got)
{
	if (!v || !got)
		return ULX_EINVAL;
	return ulx_error(laxfs_read_file(&v->fs, ino, off, buf, len, got));
}

int ulx_volume_readdir(struct ulx_volume *v, uint64_t dir, uint64_t *cookie,
		       char *name, size_t *namelen, uint64_t *ino, uint8_t *type)
{
	struct laxfs_dirent ent;
	int rc;

	if (!v || !cookie || !name || !namelen || !ino || !type)
		return ULX_EINVAL;
	rc = laxfs_readdir(&v->fs, dir, cookie, &ent);
	if (rc)
		return ulx_error(rc);
	memcpy(name, ent.name, (size_t)ent.namelen + 1);
	*namelen = ent.namelen;
	*ino = ent.ino;
	*type = ent.type;
	return 0;
}
