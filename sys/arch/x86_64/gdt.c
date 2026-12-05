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

extern uint64_t syscall_kstack;     /* isr.S: the stack syscall_entry switches to */
extern char syscall_entry[];        /* isr.S */

void tss_set_kernel_stack(uint64_t rsp0)
{
	tss.rsp0 = rsp0;
	syscall_kstack = rsp0;
}

/* MSRs for the `syscall` instruction (see syscall_entry in isr.S). */
#define MSR_EFER    0xC0000080u
#define MSR_STAR    0xC0000081u
#define MSR_LSTAR   0xC0000082u
#define MSR_SFMASK  0xC0000084u
#define EFER_SCE    (1ULL << 0)

/* Let user code use SSE (libc string functions do).  The kernel itself is
 * built without SSE and never touches these registers; a process's SSE
 * state is saved and restored by switch_to() (see proc.c). */
void sse_init(void)
{
	uint64_t cr0, cr4;

	__asm__ volatile("clts");                       /* clear TS */
	__asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
	cr0 &= ~(1ULL << 2);                            /* EM: no emulation */
	cr0 |= (1ULL << 1);                             /* MP */
	__asm__ volatile("mov %0, %%cr0" : : "r"(cr0));
	__asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
	cr4 |= (1ULL << 9) | (1ULL << 10);              /* OSFXSR, OSXMMEXCPT */
	__asm__ volatile("mov %0, %%cr4" : : "r"(cr4));
}

#define MSR_FS_BASE 0xC0000100u

void arch_set_fs_base(uint64_t base)
{
	wrmsr(MSR_FS_BASE, base);
}

void syscall_msr_init(void)
{
	/* STAR: kernel CS is SEL_KCODE (SS follows it, as SEL_KDATA does).  The
	 * sysret base is 0x10, which gives user SS 0x1b and CS 0x23. */
	wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SCE);
	wrmsr(MSR_STAR, (0x10ULL << 48) | ((uint64_t)SEL_KCODE << 32));
	wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)syscall_entry);
	wrmsr(MSR_SFMASK, RFLAGS_IF | (1ULL << 8) | (1ULL << 10));   /* IF, TF, DF */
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
