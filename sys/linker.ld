/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * linker.ld - kernel image layout.
 *
 * The boot code (.boot.*, .bootbss, .multiboot2) runs from low physical
 * memory at 1 MiB.  The kernel proper is linked at KERNEL_BASE + 2 MiB
 * but loaded at physical 2 MiB; the page tables in boot.S map the
 * 0xffffffff80000000 window onto physical 0..1 GiB.
 */

ENTRY(_start32)

KBASE = 0xffffffff80000000;

SECTIONS
{
	. = 0x100000;

	.boot : {
		KEEP(*(.multiboot2))
		*(.boot.text)
	}

	. = ALIGN(4096);
	.boot.data : {
		*(.boot.data)
	}

	.bootbss (NOLOAD) : ALIGN(4096) {
		*(.bootbss)
	}

	. = KBASE + 0x200000;
	__kernel_start = .;

	.text : AT(ADDR(.text) - KBASE) {
		*(.text .text.*)
	}

	. = ALIGN(4096);
	.rodata : AT(ADDR(.rodata) - KBASE) {
		*(.rodata .rodata.*)
		/* kernel symbol table entries (see kern/ksyms.c) */
		. = ALIGN(16);             /* the .ksyms input section is 16-aligned */
		__ksyms_start = .;
		KEEP(*(.ksyms))
		__ksyms_end = .;
	}

	. = ALIGN(4096);
	.data : AT(ADDR(.data) - KBASE) {
		*(.data .data.*)
	}

	. = ALIGN(4096);
	__bss_start = .;
	.bss : AT(ADDR(.bss) - KBASE) {
		*(.bss .bss.*)
		*(COMMON)
	}
	__bss_end = .;

	. = ALIGN(4096);
	__kernel_end = . - KBASE;

	/DISCARD/ : {
		*(.comment)
		*(.note*)
		*(.eh_frame*)
	}
}
