// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * test_fs.c - build a volume with mkfs, mount it through a file descriptor,
 * and read it back.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <laxfs/fs.h>
#include "../host/mkfs.h"

#define CHECK(x)                                                        \
	do {                                                            \
		if (!(x)) {                                             \
			fprintf(stderr, "test_fs: %s:%d: %s\n",         \
				__FILE__, __LINE__, #x);                \
			exit(1);                                        \
		}                                                       \
	} while (0)

#define SRC   "build/test_fs_src"
#define IMAGE "build/test_fs.img"
#define BIG_SIZE ((130ull << 20) + 4097)   /* crosses the 128 MiB extent */

static int fd_read(void *ctx, uint64_t off, void *buf, size_t len)
{
	int fd = *(int *)ctx;
	uint8_t *p = buf;

	while (len) {
		ssize_t r = pread(fd, p, len, (off_t)off);

		if (r <= 0)
			return LAXFS_EIO;
		p += r;
		off += (uint64_t)r;
		len -= (size_t)r;
	}
	return LAXFS_OK;
}

/* Byte n of the big file: a pattern that changes every 4 KiB and every 1 MiB. */
static uint8_t big_byte(uint64_t n)
{
	return (uint8_t)(n * 7 + (n >> 12) * 13 + (n >> 20));
}

static void write_file(const char *path, const void *data, size_t len)
{
	FILE *f = fopen(path, "wb");

	CHECK(f != NULL);
	CHECK(fwrite(data, 1, len, f) == len);
	CHECK(fclose(f) == 0);
}

static void make_source(void)
{
	static const char hello[] = "hello, laxfs\n";
	uint8_t lib[5000];
	uint8_t *big = malloc(1u << 20);
	FILE *f;

	mkdir("build", 0755);
	mkdir(SRC, 0755);
	mkdir(SRC "/lib", 0755);
	mkdir(SRC "/dir", 0755);
	mkdir(SRC "/dir/sub", 0755);
	unlink(SRC "/link");
	unlink(SRC "/hello.txt");
	write_file(SRC "/hello.txt", hello, sizeof(hello) - 1);
	for (unsigned i = 0; i < sizeof(lib); i++)
		lib[i] = (uint8_t)(i * 3);
	write_file(SRC "/lib/libx.so", lib, sizeof(lib));
	write_file(SRC "/lib/empty", "", 0);
	write_file(SRC "/dir/sub/deep.txt", "deep\n", 5);
	CHECK(symlink("hello.txt", SRC "/link") == 0);

	f = fopen(SRC "/big.bin", "wb");
	CHECK(f != NULL && big != NULL);
	for (uint64_t off = 0; off < BIG_SIZE; off += 1u << 20) {
		size_t n = BIG_SIZE - off < (1u << 20) ? (size_t)(BIG_SIZE - off) : 1u << 20;

		for (size_t i = 0; i < n; i++)
			big[i] = big_byte(off + i);
		CHECK(fwrite(big, 1, n, f) == n);
	}
	CHECK(fclose(f) == 0);
	free(big);
}

static void check_big(struct laxfs_fs *fs, uint64_t ino)
{
	uint8_t *buf = malloc(1u << 20);
	struct laxfs_inode in;
	size_t got;

	CHECK(buf != NULL);
	CHECK(laxfs_stat(fs, ino, &in) == LAXFS_OK);
	CHECK(in.size == BIG_SIZE);
	for (uint64_t off = 0; off < BIG_SIZE; off += got) {
		CHECK(laxfs_read_file(fs, ino, off, buf, 1u << 20, &got) == LAXFS_OK);
		CHECK(got > 0);
		for (size_t i = 0; i < got; i++)
			CHECK(buf[i] == big_byte(off + i));
	}
	/* A read across the extent boundary, starting part way in. */
	CHECK(laxfs_read_file(fs, ino, (128ull << 20) - 10, buf, 40, &got) == LAXFS_OK);
	CHECK(got == 40);
	for (size_t i = 0; i < got; i++)
		CHECK(buf[i] == big_byte((128ull << 20) - 10 + i));
	/* Past the end: nothing, not an error. */
	CHECK(laxfs_read_file(fs, ino, BIG_SIZE, buf, 40, &got) == LAXFS_OK);
	CHECK(got == 0);
	free(buf);
}

int main(void)
{
	struct lx_mkfs_stats st;
	struct laxfs_fs fs;
	struct laxfs_dev dev;
	uint8_t *scratch;
	int fd;
	uint64_t ino, cookie = 0, seen_bits = 0;
	struct laxfs_dirent ent;
	size_t got;
	char buf[64];
	int count = 0;

	make_source();
	CHECK(lx_mkfs(SRC, IMAGE, "test", &st) == 0);
	CHECK(st.image_bytes >= LAXFS_DATA_START + BIG_SIZE);

	fd = open(IMAGE, O_RDWR);
	CHECK(fd >= 0);
	dev.ctx = &fd;
	dev.read = fd_read;
	scratch = malloc(LAXFS_SCRATCH_SIZE);
	CHECK(scratch != NULL);
	CHECK(laxfs_mount(&fs, &dev, scratch) == LAXFS_OK);
	CHECK(strcmp((const char *)fs.sb.label, "test") == 0);

	CHECK(laxfs_resolve(&fs, "/hello.txt", &ino) == LAXFS_OK);
	CHECK(laxfs_read_file(&fs, ino, 0, buf, sizeof(buf), &got) == LAXFS_OK);
	CHECK(got == 13 && memcmp(buf, "hello, laxfs\n", 13) == 0);

	/* A symbolic link was copied, so it reads the same bytes. */
	CHECK(laxfs_resolve(&fs, "/link", &ino) == LAXFS_OK);
	CHECK(laxfs_read_file(&fs, ino, 0, buf, sizeof(buf), &got) == LAXFS_OK);
	CHECK(got == 13 && memcmp(buf, "hello, laxfs\n", 13) == 0);

	CHECK(laxfs_resolve(&fs, "/lib/libx.so", &ino) == LAXFS_OK);
	{
		uint8_t lib[5000];

		CHECK(laxfs_read_file(&fs, ino, 0, lib, sizeof(lib), &got) == LAXFS_OK);
		CHECK(got == sizeof(lib));
		for (unsigned i = 0; i < sizeof(lib); i++)
			CHECK(lib[i] == (uint8_t)(i * 3));
	}

	CHECK(laxfs_resolve(&fs, "/lib/empty", &ino) == LAXFS_OK);
	CHECK(laxfs_read_file(&fs, ino, 0, buf, sizeof(buf), &got) == LAXFS_OK);
	CHECK(got == 0);

	CHECK(laxfs_resolve(&fs, "/dir//sub/./deep.txt", &ino) == LAXFS_OK);
	CHECK(laxfs_read_file(&fs, ino, 0, buf, sizeof(buf), &got) == LAXFS_OK);
	CHECK(got == 5 && memcmp(buf, "deep\n", 5) == 0);

	CHECK(laxfs_resolve(&fs, "/big.bin", &ino) == LAXFS_OK);
	check_big(&fs, ino);

	/* Listing the root returns each name once, in hash order. */
	while (laxfs_readdir(&fs, LAXFS_ROOT_INO, &cookie, &ent) == LAXFS_OK) {
		static const char *names[] = { "hello.txt", "link", "lib", "dir", "big.bin" };

		for (unsigned i = 0; i < 5; i++) {
			if (strcmp(ent.name, names[i]) == 0)
				seen_bits |= 1ull << i;
		}
		CHECK(ent.namelen == strlen(ent.name));
		count++;
	}
	CHECK(count == 5 && seen_bits == 31);

	/* Missing names, and names under a regular file, are not found. */
	CHECK(laxfs_resolve(&fs, "/nope", &ino) == LAXFS_ENOENT);
	CHECK(laxfs_resolve(&fs, "/hello.txt/x", &ino) == LAXFS_ENOENT);
	CHECK(laxfs_resolve(&fs, "/dir/..", &ino) == LAXFS_EINVAL);
	CHECK(laxfs_resolve(&fs, "relative", &ino) == LAXFS_EINVAL);

	/* A damaged superblock slot leaves no valid copy, so mount fails. */
	{
		uint8_t byte;

		CHECK(pread(fd, &byte, 1, LAXFS_SB_RING_OFFSET + 40) == 1);
		byte ^= 0x10;
		CHECK(pwrite(fd, &byte, 1, LAXFS_SB_RING_OFFSET + 40) == 1);
		CHECK(laxfs_mount(&fs, &dev, scratch) == LAXFS_EBADFMT);
		byte ^= 0x10;
		CHECK(pwrite(fd, &byte, 1, LAXFS_SB_RING_OFFSET + 40) == 1);
		CHECK(laxfs_mount(&fs, &dev, scratch) == LAXFS_OK);
	}

	close(fd);
	free(scratch);
	printf("fs: ok (%llu inodes, %llu bytes of data)\n",
	       (unsigned long long)st.inodes, (unsigned long long)st.data_bytes);
	return 0;
}
