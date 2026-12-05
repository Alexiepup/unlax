// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * laxcheck.c - a kernel driver that reads a LaxFS volume at boot.
 *
 * It is a consumer of the volume API.  The volume is nvme2, a read-only
 * image built from examples/laxfs/root by laxfs-mkfs, and it holds:
 *
 *   /hello.txt              a short file in the root
 *   /dir/sub/note.txt       a file two directories down
 *   /lib/numbers.txt        10000 bytes in ten-byte lines, read in 4 KiB pieces
 *
 * Each byte of numbers.txt is checked against the line it belongs to, so
 * a read that lands in the wrong extent or block is caught.
 */
#include <ulx/kernel.h>
#include <ulx/abi.h>
#include <ulx/module.h>

#define VOLUME        "nvme2"
#define NUMBERS_LINES 1000u
#define NUMBERS_BYTES (NUMBERS_LINES * 10u)
#define CHUNK         4096u

static int fails;
static uint8_t chunk[CHUNK];

static void fail(const char *what)
{
	kwarn("laxcheck: %s\n", what);
	fails++;
}

/* Byte p of numbers.txt: "line 0001\n", "line 0002\n", ... */
static uint8_t numbers_byte(uint64_t p)
{
	static const char prefix[] = "line ";
	uint64_t line = p / 10 + 1;
	unsigned col = (unsigned)(p % 10);
	uint64_t div = 1;

	if (col < 5)
		return (uint8_t)prefix[col];
	if (col == 9)
		return '\n';
	for (unsigned k = col; k < 8; k++)
		div *= 10;
	return (uint8_t)('0' + (line / div) % 10);
}

/* Resolve path and check that its contents are exactly want. */
static void check_text(struct ulx_volume *v, const char *path, const char *want)
{
	uint64_t ino, size;
	uint32_t mode;
	size_t got = 0, n = strlen(want);

	if (ulx_volume_resolve(v, path, &ino)) {
		fail(path);
		return;
	}
	if (ulx_volume_stat(v, ino, &size, &mode) || size != n) {
		fail("wrong size");
		return;
	}
	if (ulx_volume_read(v, ino, 0, chunk, sizeof(chunk), &got) || got != n ||
	    memcmp(chunk, want, n) != 0) {
		fail("wrong contents");
		return;
	}
	kinfo("laxcheck: %s ok (%lu bytes)\n", path, (unsigned long)n);
}

static void check_numbers(struct ulx_volume *v)
{
	const char *path = "/lib/numbers.txt";
	uint64_t ino, size;
	uint32_t mode;

	if (ulx_volume_resolve(v, path, &ino)) {
		fail(path);
		return;
	}
	if (ulx_volume_stat(v, ino, &size, &mode) || size != NUMBERS_BYTES) {
		fail("numbers.txt has the wrong size");
		return;
	}
	for (uint64_t off = 0; off < size; ) {
		size_t got = 0;

		if (ulx_volume_read(v, ino, off, chunk, CHUNK, &got) || got == 0) {
			fail("numbers.txt read failed");
			return;
		}
		for (size_t i = 0; i < got; i++) {
			if (chunk[i] != numbers_byte(off + i)) {
				fail("numbers.txt has a wrong byte");
				return;
			}
		}
		off += got;
	}
	kinfo("laxcheck: %s ok (%lu bytes)\n", path, (unsigned long)size);
}

static int laxcheck_init(void)
{
	struct ulx_volume *v;
	uint64_t ino;
	size_t got = 0;
	int rc = ulx_volume_mount(VOLUME, &v);

	if (rc) {
		kwarn("laxcheck: cannot mount %s (%d)\n", VOLUME, rc);
		return 0;
	}
	check_text(v, "/hello.txt", "hello from a LaxFS volume");
	check_text(v, "/dir/sub/note.txt", "nested");
	check_numbers(v);

	if (ulx_volume_resolve(v, "/nope", &ino) != ULX_ENOENT)
		fail("a missing name was not reported missing");
	if (ulx_volume_resolve(v, "/hello.txt/x", &ino) != ULX_ENOENT)
		fail("a file was used as a directory");
	if (ulx_volume_resolve(v, "/dir/../hello.txt", &ino) != ULX_EINVAL)
		fail("'..' was not refused");
	if (ulx_volume_resolve(v, "/hello.txt", &ino) == 0 &&
	    ulx_volume_read(v, ino, 26, chunk, 8, &got) == 0 && got == 0)
		kinfo("laxcheck: reads past the end return nothing\n");
	else
		fail("a read past the end did not return nothing");

	if (fails == 0)
		kinfo("laxcheck: all checks passed\n");
	else
		kwarn("laxcheck: %d check(s) failed\n", fails);
	return 0;
}

ULX_MODULE(ULX_DRIVER, "laxcheck", laxcheck_init, NULL);
