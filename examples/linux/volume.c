// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * volume.c - an ordinary Linux program that reads the LaxFS volume.
 *
 * Built with musl and linked statically, like musl-hello.c; it knows only
 * the Linux ABI, through libc.  The "linux" compatibility mode runs it, and
 * the files it reads are on the volume the kernel mounts as nvme2 (see
 * examples/laxfs/root).
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, what)                                   \
	do {                                                \
		if (!(cond)) {                              \
			printf("volume: FAILED %s\n", what); \
			failures++;                         \
		}                                           \
	} while (0)

/* The byte at position p of numbers.txt: "line 0001\n", "line 0002\n", ... */
static char numbers_byte(long p)
{
	static const char prefix[] = "line ";
	long line = p / 10 + 1;
	int col = (int)(p % 10);
	long div = 1000;

	if (col < 5)
		return prefix[col];
	if (col == 9)
		return '\n';
	div = 1;
	for (int k = col; k < 8; k++)
		div *= 10;
	return (char)('0' + (line / div) % 10);
}

static void check_hello(void)
{
	char buf[64];
	struct stat st;
	int fd = open("/hello.txt", O_RDONLY);
	ssize_t n;

	CHECK(fd >= 0, "open /hello.txt");
	if (fd < 0)
		return;
	CHECK(fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 25,
	      "fstat /hello.txt");
	n = read(fd, buf, sizeof(buf) - 1);
	CHECK(n == 25, "read /hello.txt");
	if (n > 0) {
		buf[n] = '\0';
		printf("volume: /hello.txt: %s\n", buf);
	}
	CHECK(read(fd, buf, sizeof(buf)) == 0, "end of /hello.txt");
	close(fd);
}

static void check_numbers(void)
{
	char chunk[1000];
	struct stat st;
	long pos = 0;
	int fd = open("/lib/numbers.txt", O_RDONLY);
	ssize_t n;
	int same = 1;

	CHECK(fd >= 0, "open /lib/numbers.txt");
	if (fd < 0)
		return;
	CHECK(stat("/lib/numbers.txt", &st) == 0 && st.st_size == 10000,
	      "stat /lib/numbers.txt");
	while ((n = read(fd, chunk, sizeof(chunk))) > 0) {
		for (ssize_t i = 0; i < n; i++) {
			if (chunk[i] != numbers_byte(pos + i))
				same = 0;
		}
		pos += n;
	}
	CHECK(pos == 10000 && same, "contents of /lib/numbers.txt");
	if (pos == 10000 && same)
		printf("volume: /lib/numbers.txt verified (%ld bytes)\n", pos);

	CHECK(lseek(fd, 9990, SEEK_SET) == 9990, "lseek to 9990");
	n = read(fd, chunk, 10);
	CHECK(n == 10 && memcmp(chunk, "line 1000\n", 10) == 0, "read after lseek");
	CHECK(lseek(fd, -10, SEEK_END) == 9990, "lseek from the end");
	close(fd);
}

/* pread leaves the file offset alone, and a private mapping of the file
 * holds its bytes. */
static void check_pread_and_map(void)
{
	char chunk[10];
	int fd = open("/lib/numbers.txt", O_RDONLY);
	char *map;
	int same = 1;

	CHECK(fd >= 0, "open /lib/numbers.txt for pread");
	if (fd < 0)
		return;
	CHECK(pread(fd, chunk, 10, 9990) == 10 && memcmp(chunk, "line 1000\n", 10) == 0,
	      "pread of /lib/numbers.txt");
	CHECK(lseek(fd, 0, SEEK_CUR) == 0, "pread leaves the offset alone");

	map = mmap(NULL, 10000, PROT_READ, MAP_PRIVATE, fd, 0);
	CHECK(map != MAP_FAILED, "mmap /lib/numbers.txt");
	if (map != MAP_FAILED) {
		for (long i = 0; i < 10000; i++) {
			if (map[i] != numbers_byte(i))
				same = 0;
		}
		CHECK(same, "mapped contents of /lib/numbers.txt");
		if (same)
			printf("volume: pread and mmap of /lib/numbers.txt verified\n");
		munmap(map, 10000);
	}
	close(fd);
}

static void check_directory(void)
{
	static const char *want[] = { "hello.txt", "dir", "lib" };
	int seen[3] = { 0, 0, 0 };
	int count = 0;
	DIR *d = opendir("/");
	struct dirent *e;

	CHECK(d != NULL, "opendir /");
	if (!d)
		return;
	while ((e = readdir(d)) != NULL) {
		count++;
		for (int i = 0; i < 3; i++) {
			if (strcmp(e->d_name, want[i]) == 0)
				seen[i]++;
		}
	}
	closedir(d);
	/* The root may hold more than the example files (the Mesa staging adds
	 * usr/), so the check is that the expected names are there. */
	CHECK(seen[0] && seen[1] && seen[2], "listing of /");
	if (seen[0] && seen[1] && seen[2])
		printf("volume: root lists the expected entries\n");
}

static void check_refusals(void)
{
	int fd;

	errno = 0;
	fd = open("/nope", O_RDONLY);
	CHECK(fd < 0 && errno == ENOENT, "missing file is refused");
	if (fd < 0 && errno == ENOENT)
		printf("volume: /nope: missing file refused\n");

	errno = 0;
	fd = open("/hello.txt", O_WRONLY);
	CHECK(fd < 0 && errno == EROFS, "write is refused");
	if (fd < 0 && errno == EROFS)
		printf("volume: write refused, read-only\n");
}

int main(void)
{
	check_hello();
	check_numbers();
	check_pread_and_map();
	check_directory();
	check_refusals();
	if (failures == 0)
		printf("volume: all checks passed\n");
	return failures ? 1 : 0;
}
