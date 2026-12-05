// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * idt.c - the interrupt descriptor table.  Every vector points at its
 * stub in isr.S; isr_dispatch() (kern/trap.c) decides what to do.
 */
#include <ulx/kernel.h>
#include <ulx/arch.h>
#include <ulx/abi.h>

struct idt_entry {
	uint16_t offset_lo;
	uint16_t selector;
	uint8_t  ist;
	uint8_t  type_attr;
	uint16_t offset_mid;
	uint32_t offset_hi;
	uint32_t zero;
} __attribute__((packed));

struct idt_ptr {
	uint16_t limit;
	uint64_t base;
} __attribute__((packed));

#define GATE_KERNEL  0x8e   /* present, DPL 0, interrupt gate */
#define GATE_USER    0xee   /* present, DPL 3, interrupt gate */

extern uint64_t isr_stub_table[256];

static struct idt_entry idt[256] __attribute__((aligned(16)));

static void idt_set(int vec, uint64_t handler, uint8_t type_attr)
{
	idt[vec].offset_lo  = handler & 0xffff;
	idt[vec].selector   = SEL_KCODE;
	idt[vec].ist        = 0;
	idt[vec].type_attr  = type_attr;
	idt[vec].offset_mid = (handler >> 16) & 0xffff;
	idt[vec].offset_hi  = handler >> 32;
	idt[vec].zero       = 0;
}

void idt_init(void)
{
	struct idt_ptr ip;

	for (int v = 0; v < 256; v++) {
		uint8_t attr = (v == ULX_SYSCALL_VECTOR) ? GATE_USER : GATE_KERNEL;
		idt_set(v, isr_stub_table[v], attr);
	}

	ip.limit = sizeof(idt) - 1;
	ip.base = (uint64_t)idt;
	__asm__ volatile("lidt %0" : : "m"(ip));
}
