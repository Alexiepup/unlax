// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * trap.c - the single entry point for every interrupt, exception and
 * system call.  isr.S saves the registers and calls isr_dispatch().
 */
#include <ulx/kernel.h>
#include "kern.h"

static const char *exception_names[32] = {
	"divide error", "debug", "NMI", "breakpoint", "overflow",
	"bound range", "invalid opcode", "device not available",
	"double fault", "coprocessor overrun", "invalid TSS",
	"segment not present", "stack fault", "general protection",
	"page fault", "reserved", "x87 fault", "alignment check",
	"machine check", "SIMD fault", "virtualization", "control",
	"reserved", "reserved", "reserved", "reserved", "reserved",
	"reserved", "hypervisor", "VMM communication", "security", "reserved",
};

static void dump_frame(const struct trap_frame *tf)
{
	kprintf("  rip=%p rsp=%p rflags=%p cs=%x\n",
		(void *)tf->rip, (void *)tf->rsp, (void *)tf->rflags,
		(unsigned)tf->cs);
	kprintf("  rax=%p rbx=%p rcx=%p rdx=%p\n",
		(void *)tf->rax, (void *)tf->rbx, (void *)tf->rcx,
		(void *)tf->rdx);
	kprintf("  error=%p cr2=%p\n", (void *)tf->error,
		(void *)read_cr2());
}

/* The frame of the system call being handled, for ulx_proc_clone(). */
static struct trap_frame *syscall_frame;

struct trap_frame *trap_syscall_frame(void)
{
	return syscall_frame;
}

void isr_dispatch(struct trap_frame *tf)
{
	unsigned v = (unsigned)tf->vector;

	if (v == ULX_FAST_SYSCALL_VECTOR) {
		/* the `syscall` instruction: only a process in a compatibility
		 * mode has a table for it; anyone else gets -ENOSYS */
		if (cur_proc && cur_proc->compat) {
			syscall_frame = tf;
			tf->rax = (uint64_t)syscall_dispatch((unsigned)tf->rax,
							     tf->rdi, tf->rsi, tf->rdx,
							     tf->r10, tf->r8, tf->r9);
			syscall_frame = NULL;
		} else {
			tf->rax = (uint64_t)ULX_ENOSYS;
		}
		return;
	}

	if (v == ULX_SYSCALL_VECTOR) {
		syscall_frame = tf;
		tf->rax = (uint64_t)syscall_dispatch((unsigned)tf->rax,
						     tf->rdi, tf->rsi, tf->rdx,
						     tf->r10, tf->r8, tf->r9);
		syscall_frame = NULL;
		return;
	}

	if (v >= 32 && v < 48) {
		unsigned irq = v - 32;

		pic_eoi(irq);
		irq_dispatch(irq);
		if (irq == 0)
			sched_tick();      /* the PIT: preempt the running process */
		return;
	}

	if (v < 32) {
		if (tf->cs & 3) {
			/* a user program faulted: report it and end the process */
			kprintf("[ulx] %s in %s (pid %d)\n", exception_names[v],
				cur_proc ? cur_proc->name : "?",
				cur_proc ? cur_proc->pid : -1);
			dump_frame(tf);
			proc_exit(-1);
		}
		kprintf("[ulx] kernel fault: %s\n", exception_names[v]);
		dump_frame(tf);
		panic("unhandled kernel exception");
	}

	kwarn("spurious interrupt %u\n", v);
}
