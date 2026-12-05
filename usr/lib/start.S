/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * start.S - process entry point.  The kernel enters here with %rsp set to
 * the top of the user stack, minus 8.  Align it as the ABI requires, call
 * main(), and exit with its return value.
 */
	.section .text.start, "ax"
	.global _start
_start:
	xorl %ebp, %ebp
	andq $-16, %rsp
	call main
	movl %eax, %edi                  /* status for SYS_EXIT             */
	movq $0, %rax                    /* SYS_EXIT = 0                    */
	int  $0x80
1:	jmp 1b

	.section .note.GNU-stack, "", @progbits
