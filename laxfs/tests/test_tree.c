// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * test_tree.c - build trees with the host builder, read them back through
 * the cursor, and check that corruption is refused.
 */
#include <stdio.h>
#include <stdlib.h>
#include <laxfs/port.h>
#include <laxfs/tree.h>
#include "../host/tree_build.h"

#define CHECK(x)                                                        \
	do {                                                            \
		if (!(x)) {                                             \
			fprintf(stderr, "test_tree: %s:%d: %s\n",       \
				__FILE__, __LINE__, #x);                \
			exit(1);                                        \
		}                                                       \
	} while (0)

#define NITEMS 20000u

struct image {
	uint8_t *mem;
	size_t size;
	uint64_t next;
};

static uint64_t img_alloc(void *ctx, size_t len)
{
	struct image *m = ctx;
	uint64_t a = m->next;

	if (a + len > m->size)
		return 0;
	m->next += len;
	return a;
}

static int img_write(void *ctx, uint64_t addr, const void *buf, size_t len)
{
	struct image *m = ctx;

	if (addr + len > m->size)
		return LAXFS_EIO;
	memcpy(m->mem + addr, buf, len);
	return LAXFS_OK;
}

static int img_read(void *ctx, uint64_t off, void *buf, size_t len)
{
	struct image *m = ctx;

	if (off + len > m->size)
		return LAXFS_EIO;
	memcpy(buf, m->mem + off, len);
	return LAXFS_OK;
}

/* Item i: ino grows every 50 items and type depends on ino, so within an
 * ino the type is fixed and the offset is i itself. That keeps the keys
 * strictly increasing in i, which the builder requires. Value length varies
 * from 0 to 59. */
static struct laxfs_key key_of(unsigned i)
{
	struct laxfs_key k;

	k.ino = 2 + i / 50;
	k.type = 1 + (i / 50) % 3;
	k.offset = i;
	return k;
}

static unsigned vlen_of(unsigned i)
{
	return (i * 37) % 60;
}

static void value_of(unsigned i, uint8_t *dst)
{
	for (unsigned j = 0; j < vlen_of(i); j++)
		dst[j] = (uint8_t)(i + j);
}

int main(void)
{
	struct image img = { NULL, 32u << 20, 4096 };
	struct laxfs_item_in *items;
	uint8_t *vals, *cbufs;
	struct laxfs_builder b;
	struct laxfs_dev dev = { &img, img_read };
	struct laxfs_cursor c;
	struct laxfs_key k;
	uint64_t root;
	unsigned count;

	img.mem = calloc(1, img.size);
	items = calloc(NITEMS, sizeof(*items));
	vals = calloc(NITEMS, 64);
	cbufs = calloc(LAXFS_MAX_DEPTH, LAXFS_NODE_SIZE);
	CHECK(img.mem && items && vals && cbufs);

	for (unsigned i = 0; i < NITEMS; i++) {
		value_of(i, vals + (size_t)i * 64);
		items[i].key = key_of(i);
		items[i].val = vals + (size_t)i * 64;
		items[i].vlen = (uint16_t)vlen_of(i);
	}

	b.ctx = &img;
	b.alloc = img_alloc;
	b.write = img_write;
	b.tree_id = 1;
	b.generation = 7;
	for (int i = 0; i < LAXFS_FSID_LEN; i++)
		b.fsid[i] = (uint8_t)(0xa0 + i);

	CHECK(laxfs_tree_build(&b, items, NITEMS, &root) == LAXFS_OK);
	CHECK(root != 0);
	laxfs_cursor_init(&c, &dev, cbufs);

	/* Every item is found by exact key, with its value. */
	for (unsigned i = 0; i < NITEMS; i++) {
		const uint8_t *v;
		size_t vl;
		uint8_t want[64];

		CHECK(laxfs_tree_find(&c, root, &items[i].key, &v, &vl) == LAXFS_OK);
		CHECK(vl == vlen_of(i));
		value_of(i, want);
		CHECK(memcmp(v, want, vl) == 0);
	}

	/* A key below everything in an ino lands on that ino's first item. */
	for (unsigned g = 0; g < NITEMS / 50; g += 97) {
		struct laxfs_key lo = { 2 + g, 0, 0 };

		const uint8_t *v;
		size_t vl;

		CHECK(laxfs_cursor_seek(&c, root, &lo) == LAXFS_OK);
		CHECK(c.valid);
		CHECK(laxfs_cursor_item(&c, &k, &v, &vl) == LAXFS_OK);
		CHECK(laxfs_key_cmp(&k, &items[g * 50].key) == 0);
	}

	/* An absent key is not found, and a seek past the end is invalid. */
	{
		struct laxfs_key absent = key_of(5);
		const uint8_t *v;
		size_t vl;
		struct laxfs_key past = { 1u << 30, 0, 0 };

		absent.offset = 5000000000ull;
		CHECK(laxfs_tree_find(&c, root, &absent, &v, &vl) == LAXFS_ENOENT);
		CHECK(laxfs_cursor_seek(&c, root, &past) == LAXFS_OK);
		CHECK(!c.valid);
	}

	/* Walking from the start visits every item once, in order. */
	{
		struct laxfs_key first = { 0, 0, 0 };

		CHECK(laxfs_cursor_seek(&c, root, &first) == LAXFS_OK);
		count = 0;
		while (c.valid) {
			struct laxfs_key got;
			const uint8_t *v;
			size_t vl;

			CHECK(laxfs_cursor_item(&c, &got, &v, &vl) == LAXFS_OK);
			CHECK(laxfs_key_cmp(&got, &items[count].key) == 0);
			CHECK(vl == vlen_of(count));
			CHECK(laxfs_cursor_next(&c) == LAXFS_OK);
			count++;
		}
		CHECK(count == NITEMS);
	}

	/* A tree with no items is empty, not an error. */
	{
		uint64_t empty;
		struct laxfs_key any = { 1, 1, 1 };
		const uint8_t *v;
		size_t vl;

		CHECK(laxfs_tree_build(&b, items, 0, &empty) == LAXFS_OK);
		CHECK(laxfs_cursor_seek(&c, empty, &any) == LAXFS_OK);
		CHECK(!c.valid);
		CHECK(laxfs_tree_find(&c, empty, &any, &v, &vl) == LAXFS_ENOENT);
	}

	/* A value larger than a node cannot be stored. */
	{
		static uint8_t big[LAXFS_NODE_SIZE];
		struct laxfs_item_in huge = { { 1, 1, 1 }, big, LAXFS_NODE_SIZE };
		uint64_t r;

		CHECK(laxfs_tree_build(&b, &huge, 1, &r) == LAXFS_ENOSPC);
	}

	/* Flip one byte of the root node: the cursor must refuse it. */
	{
		struct laxfs_key any = { 0, 0, 0 };
		int ret;

		img.mem[root + 200] ^= 0x40;
		ret = laxfs_cursor_seek(&c, root, &any);
		CHECK(ret == LAXFS_EBADFMT);
		img.mem[root + 200] ^= 0x40;
		CHECK(laxfs_cursor_seek(&c, root, &any) == LAXFS_OK);
	}

	/* A valid node read from the wrong address is refused: its logical
	 * address field says where it belongs. Copy the root to unused space. */
	{
		struct laxfs_key any = { 0, 0, 0 };
		uint64_t copy = 30u << 20;

		memcpy(img.mem + copy, img.mem + root, LAXFS_NODE_SIZE);
		CHECK(laxfs_cursor_seek(&c, copy, &any) == LAXFS_EBADFMT);
	}

	free(img.mem);
	free(items);
	free(vals);
	free(cbufs);
	printf("tree: ok (%u items)\n", NITEMS);
	return 0;
}
