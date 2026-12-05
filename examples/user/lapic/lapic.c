// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * lapic.c - a userspace driver that reads device registers through memory.
 *
 * The local APIC sits at a fixed physical address on every x86 machine.
 * The boot manifest grants this driver that one page (mem=fee00000-fee00fff),
 * and nothing else.  It maps the page with SYS_MMIO_MAP and reads the version
 * register, which proves the mapping reaches the hardware.
 */
#include <ulx/abi.h>
#include "ulx.h"

#define LAPIC_PHYS     0xfee00000ULL
#define LAPIC_VERSION  0x30

int main(void)
{
	volatile uint32_t *regs;
	uint32_t version;
	long va = ulx_mmio_map(LAPIC_PHYS, 4096);

	if (va < 0) {
		ulx_puts("[lapic] mmio map refused\n");
		return 1;
	}
	regs = (volatile uint32_t *)(uintptr_t)va;
	version = regs[LAPIC_VERSION / 4];

	ulx_puts("[lapic] version 0x");
	ulx_puthex(version);
	ulx_puts(" read through mmio\n");
	return 0;
}
