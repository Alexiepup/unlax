// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * laxfs_mkfs.c - command line for lx_mkfs: laxfs-mkfs SRCDIR IMAGE [LABEL]
 */
#include <stdio.h>
#include "mkfs.h"

int main(int argc, char **argv)
{
	struct lx_mkfs_stats st;

	if (argc < 3 || argc > 4) {
		fprintf(stderr, "usage: laxfs-mkfs SRCDIR IMAGE [LABEL]\n");
		return 2;
	}
	if (lx_mkfs(argv[1], argv[2], argc == 4 ? argv[3] : NULL, &st))
		return 1;
	printf("laxfs-mkfs: %llu inodes, %llu bytes of file data, image %llu bytes\n",
	       (unsigned long long)st.inodes,
	       (unsigned long long)st.data_bytes,
	       (unsigned long long)st.image_bytes);
	return 0;
}
