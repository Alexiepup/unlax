// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * proc.c - processes, capabilities and the scheduler.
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
 *
 * Capabilities.  Every process starts with no hardware access.  The boot
 * manifest may grant I/O ports, IRQ lines and device memory (see the
 * grant syntax in <ulx/abi.h>).  Port grants are enforced by the CPU
 * through the I/O bitmap in the TSS, which the scheduler reloads when the
 * port owner changes.
 *
 * Exit.  A process that exits becomes a zombie.  It cannot be freed while
 * the CPU is still running on its kernel stack, so the scheduler reaps
 * zombies later, from some other process's context.
 */
#include <ulx/kernel.h>
#include "kern.h"

struct proc procs[MAX_PROCS];
struct proc *cur_proc;
static uint64_t boot_ksp;            /* saved context of kmain itself */
static struct proc *iomap_owner;     /* whose port bitmap the TSS holds */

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

static void reap(struct proc *z)
{
	char name[32];

	strncpy(name, z->name, sizeof(name));

	if (iomap_owner == z)
		iomap_owner = NULL;
	svc_drop_pid(z->pid);
	if (read_cr3() == z->cr3)
		vm_switch(vm_kernel_pml4());   /* never free the table we run on */
	vm_destroy(z->cr3);
	for (unsigned i = 0; i < KSTACK_PAGES; i++)
		pmm_free(z->kstack_pa + i * PAGE_SIZE);
	memset(z, 0, sizeof(*z));
	kinfo("reaped %s, %lu KiB free\n", name,
	      (unsigned long)(pmm_free_pages() * PAGE_SIZE / 1024));
}

/* Free every zombie except the one we are running on, if any. */
static void reap_zombies(void)
{
	for (int i = 0; i < MAX_PROCS; i++) {
		struct proc *z = &procs[i];

		if (z->state == PROC_ZOMBIE && z != cur_proc)
			reap(z);
	}
}

/* SSE state, per process.  The kernel runs without it, so the registers
 * are still the outgoing process's when switch_to() is entered. */
static inline void fpu_save(void *area)
{
	__asm__ volatile("fxsave (%0)" : : "r"(area) : "memory");
}

static inline void fpu_restore(const void *area)
{
	__asm__ volatile("fxrstor (%0)" : : "r"(area) : "memory");
}

static void switch_to(struct proc *next)
{
	struct proc *prev = cur_proc;

	if (prev)
		fpu_save(prev->fpu);
	fpu_restore(next->fpu);
	cur_proc = next;
	tss_set_kernel_stack(next->kstack_top);
	if (iomap_owner != next) {
		tss_load_iomap(next->iomap);
		iomap_owner = next;
	}
	arch_set_fs_base(next->fs_base);
	vm_switch(next->cr3);
	switch_context(prev ? &prev->ksp : &boot_ksp, next->ksp);
}

/* Run another runnable process, if there is one.  Returns when the
 * caller is picked again (or immediately if nobody else can run). */
static void sched_switch(void)
{
	struct proc *next;

	reap_zombies();
	next = pick_next();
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

/* Lay out the first frame a new process will "return" into.  User code
 * runs at IOPL 0; its port access is decided by the I/O bitmap alone. */
static void build_initial_stack(struct proc *p, uint64_t entry, uint64_t sp)
{
	struct trap_frame *tf;
	uint64_t *ret;

	tf = (struct trap_frame *)(p->kstack_top - sizeof(*tf));
	memset(tf, 0, sizeof(*tf));
	tf->rip = entry;
	tf->cs = SEL_UCODE;
	tf->ss = SEL_UDATA;
	tf->rflags = RFLAGS_IF | 0x2;
	tf->rsp = sp;

	/* switch_context frame: six callee-saved registers, then the return
	 * address, which is intr_return; it then consumes the trap frame. */
	ret = (uint64_t *)tf - 1;
	ret[0] = (uint64_t)(uintptr_t)intr_return;
	memset(ret - 6, 0, 6 * sizeof(uint64_t));
	p->ksp = (uint64_t)(uintptr_t)(ret - 6);
}

/* ---- grant parsing (see the syntax in <ulx/abi.h>) ---- */

static const char *parse_num(const char *s, int base, uint64_t *out)
{
	uint64_t v = 0;
	int n = 0;

	for (;;) {
		int d;

		if (*s >= '0' && *s <= '9')
			d = *s - '0';
		else if (base == 16 && *s >= 'a' && *s <= 'f')
			d = *s - 'a' + 10;
		else if (base == 16 && *s >= 'A' && *s <= 'F')
			d = *s - 'A' + 10;
		else
			break;
		if (d >= base)
			break;
		v = v * base + (uint64_t)d;
		s++;
		n++;
	}
	if (!n)
		return NULL;
	*out = v;
	return s;
}

/* Parse "a" or "a-b" (or "a,b,..." for decimal lists) into [lo, hi]. */
static const char *parse_range(const char *s, int base, uint64_t *lo, uint64_t *hi)
{
	s = parse_num(s, base, lo);
	if (!s)
		return NULL;
	*hi = *lo;
	if (*s == '-') {
		s = parse_num(s + 1, base, hi);
		if (!s || *hi < *lo)
			return NULL;
	}
	return s;
}

static int apply_grants(struct proc *p, const char *spec)
{
	if (!spec)
		return 0;

	while (*spec) {
		uint64_t lo, hi;

		if (strncmp(spec, "io=", 3) == 0) {
			spec += 3;
			for (;;) {
				spec = parse_range(spec, 16, &lo, &hi);
				if (!spec || hi > 0xffff)
					return -1;
				for (uint64_t port = lo; port <= hi; port++)
					p->iomap[port / 8] &= (uint8_t)~(1u << (port % 8));
				if (*spec != ',')
					break;
				spec++;
			}
		} else if (strncmp(spec, "irq=", 4) == 0) {
			spec += 4;
			for (;;) {
				spec = parse_range(spec, 10, &lo, &hi);
				if (!spec || hi >= 16)
					return -1;
				for (uint64_t irq = lo; irq <= hi; irq++)
					p->irq_mask |= (uint16_t)(1u << irq);
				if (*spec != ',')
					break;
				spec++;
			}
		} else if (strncmp(spec, "mem=", 4) == 0) {
			spec += 4;
			for (;;) {
				spec = parse_range(spec, 16, &lo, &hi);
				if (!spec || p->nmem == MAX_MEM_GRANTS)
					return -1;
				p->mem[p->nmem].lo = lo;
				p->mem[p->nmem].hi = hi;
				p->nmem++;
				if (*spec != ',')
					break;
				spec++;
			}
		} else if (strncmp(spec, "compat=", 7) == 0) {
			const char *mname = spec + 7;
			char mode[ULX_MODULE_NAME_MAX];
			size_t n = 0;

			while (mname[n] && mname[n] != '+')
				n++;
			if (!n || n >= sizeof(mode) || p->compat)
				return -1;
			memcpy(mode, mname, n);
			mode[n] = '\0';
			p->compat = compat_find(mname, n);
			if (!p->compat) {
				kwarn("%s: compat mode '%s' is not loaded\n", p->name, mode);
				return -1;
			}
			spec = mname + n;
		} else {
			return -1;
		}

		if (*spec == '+')
			spec++;
		else if (*spec)
			return -1;
	}
	return 0;
}

/* The image is built by the process's mode when it has one. */
static int load_image(const struct proc *p, uint64_t cr3,
		      const void *elf, size_t len, uint64_t *entry, uint64_t *sp)
{
	if (p->compat && p->compat->load)
		return p->compat->load(cr3, elf, len, entry, sp);
	return proc_load_elf(cr3, elf, len, entry);
}

int proc_create(const char *name, const void *elf, size_t len,
		bool driver, const char *grants)
{
	struct proc *p = NULL;
	uint64_t entry = 0, kpa = 0, cr3, sp = USER_STACK_TOP - 8;
	int rc;

	for (int i = 0; i < MAX_PROCS; i++) {
		if (procs[i].state == PROC_UNUSED) {
			p = &procs[i];
			break;
		}
	}
	if (!p)
		return ULX_ENOMEM;

	/* Grants come first: they choose the mode, and the mode builds the image. */
	memset(p, 0, sizeof(*p));
	p->pid = (int)(p - procs) + 1;
	strncpy(p->name, name, sizeof(p->name) - 1);
	p->fpu[0] = 0x7f;                              /* FCW: default x87 control */
	p->fpu[1] = 0x03;
	p->fpu[24] = 0x80;                             /* MXCSR: default, all masked */
	p->fpu[25] = 0x1f;
	memset(p->iomap, 0xff, sizeof(p->iomap));     /* no ports until granted */
	if (apply_grants(p, grants) < 0) {
		kwarn("%s: bad grant list '%s'\n", name, grants ? grants : "");
		memset(p, 0, sizeof(*p));
		return ULX_EINVAL;
	}
	if (driver && p->compat) {
		kwarn("%s: drivers cannot run in a compatibility mode\n", name);
		memset(p, 0, sizeof(*p));
		return ULX_EINVAL;
	}

	cr3 = vm_new_address_space();
	if (!cr3) {
		rc = ULX_ENOMEM;
		goto fail_slot;
	}
	/* The stack is mapped first: a mode's loader may write its start-up
	 * data there (argv, auxiliary vector) and return the stack pointer. */
	for (uint64_t va = USER_STACK_TOP - USER_STACK_SIZE;
	     va < USER_STACK_TOP; va += PAGE_SIZE) {
		if (vm_map_user_page(cr3, va, NULL) < 0) {
			rc = ULX_ENOMEM;
			goto fail_vm;
		}
	}
	if (load_image(p, cr3, elf, len, &entry, &sp) < 0) {
		kwarn("%s: bad program image\n", name);
		rc = ULX_EINVAL;
		goto fail_vm;
	}

	kpa = pmm_alloc_contig(KSTACK_PAGES);
	if (!kpa) {
		rc = ULX_ENOMEM;
		goto fail_vm;
	}

	p->cr3 = cr3;
	p->driver = driver;
	p->kstack_pa = kpa;
	p->kstack_top = (uint64_t)(uintptr_t)PHYS_TO_VIRT(kpa) + KSTACK_PAGES * PAGE_SIZE;
	p->mmio_next = USER_MMIO_BASE;
	build_initial_stack(p, entry, sp);
	p->state = PROC_RUNNABLE;

	if (p->compat)
		kinfo("started %s (pid %d, compat %s)\n", p->name, p->pid,
		      p->compat->name);
	else
		kinfo("started %s (pid %d%s)\n", p->name, p->pid,
		      driver ? ", driver" : "");
	return p->pid;

fail_vm:
	vm_destroy(cr3);
fail_slot:
	memset(p, 0, sizeof(*p));
	return rc;
}
