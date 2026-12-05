/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * isr.S - interrupt entry/exit, and the kernel context switch.
 *
 * Every vector gets a stub that pushes (error code or 0), then the vector
 * number, then jumps to isr_common, which saves the general registers into
 * a struct trap_frame (see <ulx/arch.h>) and calls isr_dispatch(frame).
 *
 * Kernel stacks hold two kinds of resume points:
 *   - a trap frame: the thread was interrupted in user mode, or entered
 *     the kernel through int $0x80.  intr_return restores it with iretq.
 *   - a switch_context frame: the thread gave up the CPU from inside the
 *     kernel (blocking IPC, yield, timer tick).  switch_context restores
 *     callee-saved registers and returns to its caller.
 * A brand-new process starts from a switch_context frame that "returns"
 * into intr_return with a prepared trap frame above it.
 */

	.section .text
	.altmacro

	.macro isr_gen n
	.align 16
	.global isr_stub_\n
isr_stub_\n:
	.if ((\n == 8) | (\n == 10) | (\n == 11) | (\n == 12) | (\n == 13) | (\n == 14) | (\n == 17) | (\n == 21) | (\n == 29) | (\n == 30)) == 0
	pushq $0                          /* no CPU error code: push a dummy */
	.endif
	pushq $\n
	jmp isr_common
	.section .rodata.isrtab, "a"
	.quad isr_stub_\n
	.text
	.endm

	/* table of stub addresses, indexed by vector (filled by isr_gen) */
	.section .rodata.isrtab, "a"
	.global isr_stub_table
	.align 8
isr_stub_table:
	.text

	.set i, 0
	.rept 256
	isr_gen %i
	.set i, i + 1
	.endr

	.noaltmacro

isr_common:
	pushq %rax
	pushq %rbx
	pushq %rcx
	pushq %rdx
	pushq %rsi
	pushq %rdi
	pushq %rbp
	pushq %r8
	pushq %r9
	pushq %r10
	pushq %r11
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15

	/* isr_dispatch(frame).  Keep the stack 16-byte aligned for the call;
	 * %rbp is restored from the frame below, so using it here is safe. */
	movq %rsp, %rdi
	movq %rsp, %rbp
	andq $-16, %rsp
	call isr_dispatch
	movq %rbp, %rsp

	.global intr_return
intr_return:
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %r11
	popq %r10
	popq %r9
	popq %r8
	popq %rbp
	popq %rdi
	popq %rsi
	popq %rdx
	popq %rcx
	popq %rbx
	popq %rax
	addq $16, %rsp                    /* vector and error code */
	iretq

/*
 * The `syscall` instruction entry.  A process in a compatibility mode makes
 * its calls this way, and the mode's bolt defines what they mean.  The CPU
 * leaves %rsp on the user stack, puts the user rip in %rcx and rflags in
 * %r11, loads CS and SS from STAR and clears IF (SFMASK).  We switch to the thread's kernel
 * stack, build the frame an interrupt would have built, and join isr_common
 * with the pseudo-vector ULX_FAST_SYSCALL_VECTOR.  Interrupts stay off.
 */
	.section .data
	.align 8
	.global syscall_kstack
syscall_kstack:
	.quad 0                             /* top of the running thread's kernel stack */
syscall_user_rsp:
	.quad 0
	.text

	.global syscall_entry
syscall_entry:
	movq %rsp, syscall_user_rsp(%rip)
	movq syscall_kstack(%rip), %rsp
	pushq $0x1b                         /* SEL_UDATA: ss */
	pushq syscall_user_rsp(%rip)        /* rsp */
	pushq %r11                          /* rflags */
	pushq $0x23                         /* SEL_UCODE: cs */
	pushq %rcx                          /* rip */
	pushq $0                            /* error */
	pushq $0x100                        /* ULX_FAST_SYSCALL_VECTOR */
	jmp isr_common

/*
 * void switch_context(uint64_t *save_ksp, uint64_t next_ksp)
 *
 * Saves the callee-saved registers on the current stack, stores the stack
 * pointer in *save_ksp, switches to next_ksp and restores the registers
 * saved there.  Returns (on the new stack) to whoever last switched away.
 */
	.global switch_context
switch_context:
	pushq %rbp
	pushq %rbx
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
	movq %rsp, (%rdi)
	movq %rsi, %rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rbx
	popq %rbp
	ret

/*
 * void call_on_stack(void *stack_top, void (*fn)(void))
 * Moves %rsp to a new stack and calls fn there.  fn must not return.
 */
	.global call_on_stack
call_on_stack:
	movq %rdi, %rsp
	callq *%rsi
	ud2

	.section .note.GNU-stack, "", @progbits
