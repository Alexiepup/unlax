/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * arch.h - x86_64 primitives and the interrupt frame layout.
 */
#ifndef ULX_ARCH_H
#define ULX_ARCH_H

#include <ulx/kernel.h>

static inline void outb(uint16_t port, uint8_t v)
{
	__asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
	uint8_t v;
	__asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
	return v;
}

static inline void outw(uint16_t port, uint16_t v)
{
	__asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port));
}

static inline void outl(uint16_t port, uint32_t v)
{
	__asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint32_t inl(uint16_t port)
{
	uint32_t v;
	__asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
	return v;
}

static inline void io_wait(void)
{
	outb(0x80, 0);
}

static inline void cpu_halt(void)
{
	__asm__ volatile("hlt");
}

static inline void irq_disable(void)
{
	__asm__ volatile("cli" ::: "memory");
}

static inline void irq_enable(void)
{
	__asm__ volatile("sti" ::: "memory");
}

static inline uint64_t read_cr2(void)
{
	uint64_t v;
	__asm__ volatile("mov %%cr2, %0" : "=r"(v));
	return v;
}

static inline uint64_t read_cr3(void)
{
	uint64_t v;
	__asm__ volatile("mov %%cr3, %0" : "=r"(v));
	return v;
}

static inline void write_cr3(uint64_t v)
{
	__asm__ volatile("mov %0, %%cr3" : : "r"(v) : "memory");
}

static inline uint64_t rdmsr(uint32_t msr)
{
	uint32_t lo, hi;
	__asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
	return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t v)
{
	__asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)v),
			 "d"((uint32_t)(v >> 32)));
}

/* Saved CPU state.  Built by the interrupt stubs in arch/x86_64/isr.S;
 * the layout must match the push/pop order there exactly. */
struct trap_frame {
	uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
	uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
	uint64_t vector, error;
	/* pushed by the CPU */
	uint64_t rip, cs, rflags, rsp, ss;
} __attribute__((packed));

/* Selectors (see arch/x86_64/gdt.c) */
#define SEL_KCODE   0x08
#define SEL_KDATA   0x10
#define SEL_UDATA   0x1b   /* 0x18 | RPL 3 */
#define SEL_UCODE   0x23   /* 0x20 | RPL 3 */
#define SEL_TSS     0x28

/* Pseudo-vector for the `syscall` instruction (no IDT entry: the entry stub
 * builds the frame itself).  Lets the kernel tell it from int $0x80. */
#define ULX_FAST_SYSCALL_VECTOR 0x100

/* one bit per I/O port, 65536 ports */
#define IO_BITMAP_BYTES 8192

#define RFLAGS_IF   (1ULL << 9)
#define RFLAGS_IOPL3 (3ULL << 12)  /* granted to userspace drivers */

#endif /* ULX_ARCH_H */
