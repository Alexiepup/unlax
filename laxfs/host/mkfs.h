/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * mkfs.h - write a read-only LaxFS volume from a host directory.
 */
#ifndef LAXFS_HOST_MKFS_H
#define LAXFS_HOST_MKFS_H

#include <stdint.h>

struct lx_mkfs_stats {
	uint64_t inodes;
	uint64_t data_bytes;
	uint64_t image_bytes;
};

/*
 * Create (or overwrite) image with the contents of the directory src.
 * Symbolic links are followed and their targets copied. Other special files
 * are skipped with a warning. Returns 0 on success, or -1 after printing
 * the reason to stderr.
 */
int lx_mkfs(const char *src, const char *image, const char *label,
	    struct lx_mkfs_stats *st);

#endif
