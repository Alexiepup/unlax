/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * user.ld - link layout for static user programs (ET_EXEC).
 * Every segment is page-aligned so the kernel can map pages cleanly.
 * The kernel loads at USER_CODE_BASE (4 MiB); see sys/include/ulx/kernel.h.
 */
ENTRY(_start)

SECTIONS
{
	. = 0x400000;

	.text : ALIGN(4096) {
		*(.text.start)
		*(.text .text.*)
	}
	.rodata : ALIGN(4096) {
		*(.rodata .rodata.*)
	}
	.data : ALIGN(4096) {
		*(.data .data.*)
	}
	.bss : ALIGN(4096) {
		*(.bss .bss.*)
		*(COMMON)
	}

	/DISCARD/ : {
		*(.comment)
		*(.note*)
		*(.eh_frame*)
	}
}
