// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * initrd.c - reader for the boot archive passed in as a Multiboot module.
 *
 * Format (all integers little-endian u32, every field padded to 8 bytes):
 *
 *   "ULXI"                                   magic, 4 bytes, then version u32
 *   repeat:
 *     kind      u32    (enum initrd_kind)
 *     name_len  u32
 *     data_len  u32
 *     name      name_len bytes, padded
 *     data      data_len bytes, padded
 *
 * The archive is read once, in order, at boot.  The order of entries is
 * the boot order: userspace drivers, then bolts and kernel drivers, then
 * init programs.  tools/mkinitrd.py builds it.
 */
#include <ulx/kernel.h>
#include "kern.h"

#define ULXI_MAGIC   0x49584c55u   /* "ULXI" little-endian */
#define ULXI_VERSION 1u

static const uint8_t *cur;
static const uint8_t *limit;

static uint32_t rd32(const uint8_t *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

int initrd_open(uint64_t phys, uint64_t end)
{
	const uint8_t *p = PHYS_TO_VIRT(phys);

	if (end - phys < 8 || rd32(p) != ULXI_MAGIC || rd32(p + 4) != ULXI_VERSION)
		return -1;
	cur = p + 8;
	limit = PHYS_TO_VIRT(end);
	return 0;
}

int initrd_next(struct initrd_entry *e)
{
	uint32_t kind, name_len, data_len;
	size_t name_pad, data_pad;

	if (!cur || cur >= limit)
		return 0;
	if (limit - cur < 12)
		panic("initrd: truncated entry header");

	kind = rd32(cur);
	name_len = rd32(cur + 4);
	data_len = rd32(cur + 8);
	cur += 12;

	name_pad = ALIGN_UP((size_t)name_len, 8);
	data_pad = ALIGN_UP((size_t)data_len, 8);
	if ((size_t)(limit - cur) < name_pad + data_pad)
		panic("initrd: truncated entry");

	e->kind = kind;
	e->name = (const char *)cur;
	e->size = data_len;
	cur += name_pad;
	e->data = cur;
	cur += data_pad;
	return 1;
}
