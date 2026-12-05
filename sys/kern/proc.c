// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * proc.c - processes and the scheduler.
 *
 * A process is one address space, one kernel stack and one user thread.
 * Scheduling is round-robin and preemptive: the PIT ticks at 100 Hz and
 * every tick lets the next runnable process run.
 *
 * The kernel is not preemptible.  Interrupts are off while the kernel
 * runs, except when a process blocks and the CPU is idle waiting for an
 * interrupt to wake somebody.  A process that gives up the CPU inside the
 * kernel does so with switch_context(); a process that is interrupted in
 * user mode resumes through its trap frame.  Both kinds of resume point
 * live on the process's kernel stack.
 */
#include <ulx/kernel.h>
#include "kern.h"

struct proc procs[MAX_PROCS];
struct proc *cur_proc;
static uint64_t boot_ksp;            /* saved context of kmain itself */

static struct proc *pick_next(void)
{
	int start = cur_proc ? (int)(cur_proc - procs) + 1 : 0;

	for (int i = 0; i < MAX_PROCS; i++) {
		struct proc *p = &procs[(start + i) % MAX_PROCS];
		if (p->state == PROC_RUNNABLE)
			return p;
	}
	return NULL;
}

static void switch_to(struct proc *next)
{
	struct proc *prev = cur_proc;

	cur_proc = next;
	tss_set_kernel_stack(next->kstack_top);
	vm_switch(next->cr3);
	switch_context(prev ? &prev->ksp : &boot_ksp, next->ksp);
}

/* Run another runnable process, if there is one.  Returns when the
 * caller is picked again (or immediately if nobody else can run). */
static void sched_switch(void)
{
	struct proc *next = pick_next();

	if (!next || next == cur_proc)
		return;
	switch_to(next);
}

void sched_yield(void)
{
	sched_switch();
}

void sched_tick(void)
{
	if (cur_proc)
		sched_switch();
}

/* Wait with interrupts on until some interrupt makes a process runnable. */
static void idle_once(void)
{
	irq_enable();
	cpu_halt();
	irq_disable();
}

struct proc *proc_by_pid(int pid)
{
	if (pid < 1 || pid > MAX_PROCS)
		return NULL;
	struct proc *p = &procs[pid - 1];
	return p->state == PROC_UNUSED ? NULL : p;
}

/* Live ordinary programs.  Drivers do not count: a driver may wait for
 * hardware forever, and the machine still has finished its work. */
int proc_user_live_count(void)
{
	int n = 0;
	for (int i = 0; i < MAX_PROCS; i++) {
		struct proc *p = &procs[i];
		if ((p->state == PROC_RUNNABLE || p->state == PROC_BLOCKED) &&
		    !p->driver)
			n++;
	}
	return n;
}

void proc_wake(struct proc *p)
{
	if (p->state == PROC_BLOCKED)
		p->state = PROC_RUNNABLE;
}

void proc_block(enum block_reason why)
{
	cur_proc->state = PROC_BLOCKED;
	cur_proc->why = why;

	while (cur_proc->state != PROC_RUNNABLE) {
		sched_switch();
		if (cur_proc->state == PROC_RUNNABLE)
			break;
		idle_once();
	}
	cur_proc->why = BLOCK_NONE;
}

__noreturn void proc_exit(int status)
{
	cur_proc->exit_status = status;
	cur_proc->state = PROC_ZOMBIE;
	kinfo("%s (pid %d) exited with status %d\n",
	      cur_proc->name, cur_proc->pid, status);

	for (;;) {
		sched_switch();
		if (proc_user_live_count() == 0) {
			kinfo("all programs finished; powering off\n");
			kexit(0);
		}
		idle_once();
	}
}

void sched_start(void)
{
	struct proc *first = pick_next();

	if (!first) {
		kinfo("no processes to run; powering off\n");
		kexit(0);
	}
	switch_to(first);
	panic("scheduler returned to boot context");
}

/* Lay out the first frame a new process will "return" into. */
static void build_initial_stack(struct proc *p, uint64_t entry, bool driver)
{
	struct trap_frame *tf;
	uint64_t *ret;

	tf = (struct trap_frame *)(p->kstack_top - sizeof(*tf));
	memset(tf, 0, sizeof(*tf));
	tf->rip = entry;
	tf->cs = SEL_UCODE;
	tf->ss = SEL_UDATA;
	tf->rflags = RFLAGS_IF | 0x2 | (driver ? RFLAGS_IOPL3 : 0);
	tf->rsp = USER_STACK_TOP - 8;

	/* switch_context frame: six callee-saved registers, then the return
	 * address, which is intr_return; it then consumes the trap frame. */
	ret = (uint64_t *)tf - 1;
	ret[0] = (uint64_t)(uintptr_t)intr_return;
	memset(ret - 6, 0, 6 * sizeof(uint64_t));
	p->ksp = (uint64_t)(uintptr_t)(ret - 6);
}

int proc_create(const char *name, const void *elf, size_t len, bool driver)
{
	struct proc *p = NULL;
	uint64_t entry, kpa;
	uint64_t cr3;

	for (int i = 0; i < MAX_PROCS; i++) {
		if (procs[i].state == PROC_UNUSED) {
			p = &procs[i];
			p->pid = i + 1;
			break;
		}
	}
	if (!p)
		return ULX_ENOMEM;

	cr3 = vm_new_address_space();
	if (!cr3)
		return ULX_ENOMEM;
	if (proc_load_elf(cr3, elf, len, &entry) < 0) {
		kwarn("%s: bad program image\n", name);
		return ULX_EINVAL;
	}
	for (uint64_t va = USER_STACK_TOP - USER_STACK_SIZE;
	     va < USER_STACK_TOP; va += PAGE_SIZE) {
		if (vm_map_user_page(cr3, va, NULL) < 0)
			return ULX_ENOMEM;
	}

	kpa = pmm_alloc_contig(KSTACK_PAGES);
	if (!kpa)
		return ULX_ENOMEM;

	memset(p, 0, sizeof(*p));
	p->pid = (int)(p - procs) + 1;
	strncpy(p->name, name, sizeof(p->name) - 1);
	p->cr3 = cr3;
	p->driver = driver;
	p->kstack_pa = kpa;
	p->kstack_top = (uint64_t)(uintptr_t)PHYS_TO_VIRT(kpa) + KSTACK_PAGES * PAGE_SIZE;
	build_initial_stack(p, entry, driver);
	p->state = PROC_RUNNABLE;

	kinfo("started %s (pid %d%s)\n", p->name, p->pid,
	      driver ? ", driver" : "");
	return p->pid;
}
