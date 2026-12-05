// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * pmm.c - physical page allocator.
 *
 * One bit per 4 KiB frame over the first 4 GiB, built from the Multiboot
 * memory map.  Everything not marked available by the firmware is
 * reserved, and so are the kernel image and the boot area below 2 MiB.
 * A frame is handed out as its physical address; use PHYS_TO_VIRT() to
 * touch it.
 */
#include <ulx/kernel.h>
#include "kern.h"

#define PMM_FRAMES  (DIRECT_LIMIT / PAGE_SIZE)     /* 1,048,576 frames */

extern char __kernel_end[];          /* physical end of the kernel image */

static uint64_t bitmap[PMM_FRAMES / 64];   /* 1 = in use */
static size_t hint;                        /* next frame to try */
static size_t free_frames;

static void mark(uint64_t frame, int used)
{
	if (frame >= PMM_FRAMES)
		return;
	uint64_t bit = 1ULL << (frame % 64);
	if (used) {
		if (!(bitmap[frame / 64] & bit))
			free_frames--;
		bitmap[frame / 64] |= bit;
	} else {
		if (bitmap[frame / 64] & bit)
			free_frames++;
		bitmap[frame / 64] &= ~bit;
	}
}

static void mark_range(uint64_t start, uint64_t end, int used)
{
	uint64_t f0 = ALIGN_UP(start, PAGE_SIZE) / PAGE_SIZE;
	uint64_t f1 = ALIGN_DOWN(end, PAGE_SIZE) / PAGE_SIZE;

	for (uint64_t f = f0; f < f1; f++)
		mark(f, used);
}

/* Reserve every frame that touches [start, end): rounds outward. */
void pmm_reserve(uint64_t start, uint64_t end)
{
	uint64_t f0 = ALIGN_DOWN(start, PAGE_SIZE) / PAGE_SIZE;
	uint64_t f1 = ALIGN_UP(end, PAGE_SIZE) / PAGE_SIZE;

	for (uint64_t f = f0; f < f1; f++)
		mark(f, 1);
}

static void free_range(uint64_t base, uint64_t len)
{
	if (base >= DIRECT_LIMIT)
		return;
	if (base + len > DIRECT_LIMIT)
		len = DIRECT_LIMIT - base;
	mark_range(base, base + len, 0);
}

void pmm_init(void)
{
	/* start with everything reserved */
	memset(bitmap, 0xff, sizeof(bitmap));
	free_frames = 0;

	boot_each_available_range(free_range);

	/* the first 2 MiB hold firmware data, the boot code and the kernel
	 * image; keep all of it out of the pool */
	pmm_reserve(0, (uint64_t)(uintptr_t)__kernel_end);
	pmm_reserve(0, 0x200000);
	kinfo("pmm: %lu MiB free\n",
	      (unsigned long)(free_frames * PAGE_SIZE >> 20));
}

uint64_t pmm_alloc(void)
{
	for (size_t n = 0; n < PMM_FRAMES; n++) {
		size_t f = (hint + n) % PMM_FRAMES;
		if (bitmap[f / 64] == ~0ULL) {       /* skip full words fast */
			n += 63 - (f % 64);
			continue;
		}
		if (!(bitmap[f / 64] & (1ULL << (f % 64)))) {
			mark(f, 1);
			hint = f + 1;
			return (uint64_t)f * PAGE_SIZE;
		}
	}
	return 0;
}

/* n physically contiguous frames; returns the first, or 0. */
uint64_t pmm_alloc_contig(size_t n)
{
	size_t run = 0, start = 0;

	for (size_t f = 0; f < PMM_FRAMES; f++) {
		if (bitmap[f / 64] & (1ULL << (f % 64))) {
			run = 0;
			continue;
		}
		if (run == 0)
			start = f;
		if (++run == n) {
			for (size_t i = start; i < start + n; i++)
				mark(i, 1);
			return (uint64_t)start * PAGE_SIZE;
		}
	}
	return 0;
}

uint64_t pmm_alloc_zeroed(void)
{
	uint64_t pa = pmm_alloc();
	if (pa)
		memset(PHYS_TO_VIRT(pa), 0, PAGE_SIZE);
	return pa;
}

void pmm_free(uint64_t pa)
{
	mark(pa / PAGE_SIZE, 0);
	if (pa / PAGE_SIZE < hint)
		hint = pa / PAGE_SIZE;
}

size_t pmm_free_pages(void)
{
	return free_frames;
}
