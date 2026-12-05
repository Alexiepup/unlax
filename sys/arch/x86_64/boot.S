/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * boot.S - entry point from a Multiboot 2 loader (GRUB).
 *
 * The loader (GRUB, multiboot2) leaves us in 32-bit protected mode with
 * paging off, %eax = 0x36d76289 and %ebx = the boot information pointer.  This file:
 *
 *   1. builds boot page tables: low 4 GiB identity-mapped, the same 4 GiB
 *      at 0xffff800000000000 (direct map), and the kernel image at
 *      0xffffffff80000000 (see <ulx/kernel.h>);
 *   2. enables PAE, long mode and paging, and far-jumps to 64-bit code;
 *   3. zeroes .bss and calls kmain(multiboot_info_physical).
 *
 * Everything in .boot.* and .bootbss lives at low physical addresses and
 * is reachable through the identity map while this code runs.
 */

#define MB2_MAGIC        0xe85250d6
#define MB2_ARCH_I386    0

	/* Multiboot 2 header: must sit in the first 32 KiB of the image. */
	.section .multiboot2, "a"
	.align 8
mb2_header_start:
	.long MB2_MAGIC
	.long MB2_ARCH_I386
	.long mb2_header_end - mb2_header_start
	.long -(MB2_MAGIC + MB2_ARCH_I386 + (mb2_header_end - mb2_header_start))
	/* end tag */
	.short 0
	.short 0
	.long 8
mb2_header_end:

	/* ---- 32-bit entry ---- */
	.section .boot.text, "ax"
	.code32
	.global _start32
_start32:
	cli
	movl %ebx, boot_mbinfo_phys          /* keep multiboot info pointer */
	movl $boot_stack_top, %esp

	/* fill the 2048 2 MiB page entries (4 GiB): PRESENT | RW | PS */
	movl $boot_pd, %edi
	movl $2048, %ecx
	movl $0x83, %eax
	xorl %edx, %edx
1:	movl %eax, (%edi)
	movl %edx, 4(%edi)
	addl $0x200000, %eax
	addl $8, %edi
	loop 1b

	lgdt boot_gdt_desc

	movl $boot_pml4, %eax
	movl %eax, %cr3

	movl %cr4, %eax
	orl  $(1 << 5), %eax                 /* CR4.PAE */
	movl %eax, %cr4

	movl $0xC0000080, %ecx               /* IA32_EFER */
	rdmsr
	orl  $(1 << 8), %eax                 /* EFER.LME */
	wrmsr

	movl %cr0, %eax
	orl  $((1 << 31) | 1), %eax          /* CR0.PG | CR0.PE */
	movl %eax, %cr0

	ljmp $0x08, $_start64

	/* ---- 64-bit code ---- */
	.code64
	.global _start64
_start64:
	movw $0x10, %ax
	movw %ax, %ds
	movw %ax, %es
	movw %ax, %ss
	xorw %ax, %ax
	movw %ax, %fs
	movw %ax, %gs

	movl boot_mbinfo_phys(%rip), %ebx    /* %ebx survives the rep stosb */

	/* zero .bss: high-half addresses, mapped above */
	movabsq $__bss_end, %rcx
	movabsq $__bss_start, %rdi
	subq    %rdi, %rcx
	xorl    %eax, %eax
	rep stosb

	movl    %ebx, %edi                   /* arg0 = multiboot info (phys) */
	movq    $boot_stack_top, %rsp        /* low identity alias */
	movabsq $kmain, %rax
	callq   *%rax

	/* kmain must not return */
1:	cli
	hlt
	jmp 1b

	/* ---- data that must be in the loaded image ---- */
	.section .boot.data, "aw"
	.align 8
boot_mbinfo_phys:
	.long 0

	.align 8
boot_gdt:
	.quad 0x0000000000000000             /* null                     */
	.quad 0x00af9a000000ffff             /* 0x08: 64-bit code, ring 0 */
	.quad 0x00cf92000000ffff             /* 0x10: data, ring 0        */
boot_gdt_end:
boot_gdt_desc:
	.word boot_gdt_end - boot_gdt - 1
	.long boot_gdt

	/* Page-table root.  Entries are physical addresses | flags.
	 *   PML4[0]   identity map of the low 4 GiB    -> boot_pdpt
	 *   PML4[256] direct map at 0xffff800000000000 -> boot_pdpt
	 *   PML4[511] kernel image, 0xffffffff80000000 -> boot_pdpt_kern
	 * Every address space copies entries 256..511, so the kernel half
	 * (including the shared boot_pdpt_kern) is visible everywhere. */
	.align 4096
	.global boot_pml4
boot_pml4:
	.quad boot_pdpt + 3
	.fill 255, 8, 0
	.quad boot_pdpt + 3
	.fill 254, 8, 0
	.quad boot_pdpt_kern + 3

	.align 4096
boot_pdpt:
	.quad boot_pd + 0x0000 + 3
	.quad boot_pd + 0x1000 + 3
	.quad boot_pd + 0x2000 + 3
	.quad boot_pd + 0x3000 + 3
	.fill 508, 8, 0

	.align 4096
	.global boot_pdpt_kern
boot_pdpt_kern:
	.fill 510, 8, 0
	.quad boot_pd + 3                    /* 0xffffffff80000000 .. BFFFFFFF */
	.fill 1, 8, 0                        /* 0xffffffffc0000000: modules     */

	/* ---- zero-initialised boot memory (not part of the file) ---- */
	.section .bootbss, "aw", @nobits
	.align 4096
boot_pd:
	.skip 16384
	.align 16
boot_stack:
	.skip 16384
boot_stack_top:
