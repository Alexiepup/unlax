// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * boot.c - reads the Multiboot 2 information structure left by the loader.
 *
 * We need two things from it: the memory map (which frames are RAM), and
 * the initrd, which the loader passes as the first module.
 */
#include <ulx/kernel.h>
#include <ulx/multiboot.h>
#include "kern.h"

static const struct mb2_info *info;

void boot_init(uint64_t info_phys)
{
	info = PHYS_TO_VIRT(info_phys);
}

/* First tag of the given type, or NULL. */
static const struct mb2_tag *find_tag(uint32_t type)
{
	const uint8_t *p = (const uint8_t *)info + sizeof(*info);
	const uint8_t *end = (const uint8_t *)info + info->total_size;

	while (p + sizeof(struct mb2_tag) <= end) {
		const struct mb2_tag *t = (const void *)p;

		if (t->type == MB2_TAG_END)
			break;
		if (t->type == type)
			return t;
		if (t->size < sizeof(*t))
			break;
		p += ALIGN_UP(t->size, 8);
	}
	return NULL;
}

int boot_find_module(uint64_t *start, uint64_t *end)
{
	const struct mb2_tag_module *m;

	if (!info)
		return -1;
	m = (const void *)find_tag(MB2_TAG_MODULE);
	if (!m)
		return -1;
	*start = m->mod_start;
	*end = m->mod_end;
	return 0;
}

void boot_each_available_range(void (*fn)(uint64_t base, uint64_t len))
{
	const struct mb2_tag_mmap *mm = (const void *)find_tag(MB2_TAG_MMAP);
	const uint8_t *p, *end;

	if (!mm || mm->entry_size < sizeof(struct mb2_mmap_entry))
		panic("bootloader gave no memory map");

	p = (const uint8_t *)mm + sizeof(*mm);
	end = (const uint8_t *)mm + mm->size;
	for (; p + mm->entry_size <= end; p += mm->entry_size) {
		const struct mb2_mmap_entry *e = (const void *)p;

		if (e->type == MB2_MMAP_AVAILABLE)
			fn(e->base_addr, e->length);
	}
}
