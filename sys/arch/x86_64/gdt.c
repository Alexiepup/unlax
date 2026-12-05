// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * gdt.c - the global descriptor table and the task state segment.
 *
 * In 64-bit mode segmentation is mostly flat.  What still matters:
 *   - the ring 0 / ring 3 code and data selectors,
 *   - the TSS, whose rsp0 is the kernel stack the CPU switches to when a
 *     user-mode program traps (system call, timer, fault).
 */
#include <ulx/kernel.h>
#include <ulx/arch.h>

struct tss64 {
	uint32_t reserved0;
	uint64_t rsp0, rsp1, rsp2;
	uint64_t reserved1;
	uint64_t ist[7];
	uint64_t reserved2;
	uint16_t reserved3;
	uint16_t iomap_base;
	/* I/O permission bitmap: one bit per port, set = denied.  The CPU
	 * requires a byte of all ones after the last bit, hence + 1. */
	uint8_t  iomap[IO_BITMAP_BYTES + 1];
} __attribute__((packed));

static uint64_t gdt[7] __attribute__((aligned(16)));
static struct tss64 tss __attribute__((aligned(16)));

struct gdt_ptr {
	uint16_t limit;
	uint64_t base;
} __attribute__((packed));

static void set_tss_descriptor(uint64_t base, uint32_t limit)
{
	uint64_t lo = 0, hi = 0;

	lo |= limit & 0xffff;
	lo |= (base & 0xffffffULL) << 16;
	lo |= 0x89ULL << 40;              /* present, DPL 0, 64-bit TSS (avail) */
	lo |= ((uint64_t)((limit >> 16) & 0xf)) << 48;
	lo |= ((base >> 24) & 0xff) << 56;
	hi  = base >> 32;
	gdt[5] = lo;
	gdt[6] = hi;
}

void tss_set_kernel_stack(uint64_t rsp0)
{
	tss.rsp0 = rsp0;
}

/* Install the I/O bitmap of the process about to run.  The CPU checks it
 * for every port access from ring 3. */
void tss_load_iomap(const uint8_t *bitmap)
{
	memcpy(tss.iomap, bitmap, IO_BITMAP_BYTES);
}

void gdt_init(void)
{
	struct gdt_ptr gp;

	gdt[0] = 0x0000000000000000ULL;   /* null                         */
	gdt[1] = 0x00af9a000000ffffULL;   /* 0x08 kernel code, 64-bit     */
	gdt[2] = 0x00cf92000000ffffULL;   /* 0x10 kernel data             */
	gdt[3] = 0x00cff2000000ffffULL;   /* 0x18 user data, ring 3       */
	gdt[4] = 0x00affa000000ffffULL;   /* 0x20 user code, ring 3, 64-bit */

	memset(&tss, 0, sizeof(tss));
	memset(tss.iomap, 0xff, sizeof(tss.iomap));    /* deny every port by default */
	tss.iomap_base = offsetof(struct tss64, iomap);
	set_tss_descriptor((uint64_t)&tss, sizeof(tss) - 1);

	gp.limit = sizeof(gdt) - 1;
	gp.base = (uint64_t)gdt;
	__asm__ volatile("lgdt %0" : : "m"(gp));

	/* reload CS through a far return */
	__asm__ volatile(
		"pushq $%c[cs]\n\t"
		"leaq 1f(%%rip), %%rax\n\t"
		"pushq %%rax\n\t"
		"lretq\n"
		"1:\n\t"
		"movw $%c[ds], %%ax\n\t"
		"movw %%ax, %%ds\n\t"
		"movw %%ax, %%es\n\t"
		"movw %%ax, %%ss\n\t"
		: : [cs] "i"(SEL_KCODE), [ds] "i"(SEL_KDATA) : "rax", "memory");

	__asm__ volatile("ltr %%ax" : : "a"((uint16_t)SEL_TSS));
}
