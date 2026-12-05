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

/* Is some process other than `except` using address space cr3?  (Threads
 * share one.)  A zombie counts: its address space is freed only when the
 * last one goes. */
static bool cr3_used(uint64_t cr3, const struct proc *except)
{
	for (int i = 0; i < MAX_PROCS; i++) {
		const struct proc *p = &procs[i];

		if (p != except && p->state != PROC_UNUSED && p->cr3 == cr3)
			return true;
	}
	return false;
}

static bool cr3_shared(const struct proc *z)
{
	return cr3_used(z->cr3, z);
}

static void free_kstack(uint64_t kpa)
{
	for (unsigned i = 0; i < KSTACK_PAGES; i++)
		pmm_free(kpa + i * PAGE_SIZE);
}

/* The first process slot that is not in use, or NULL. */
static struct proc *free_slot(void)
{
	for (int i = 0; i < MAX_PROCS; i++) {
		if (procs[i].state == PROC_UNUSED)
			return &procs[i];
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
	if (!cr3_shared(z)) {
		if (read_cr3() == z->cr3)
			vm_switch(vm_kernel_pml4());   /* never free the table we run on */
		vm_destroy(z->cr3);
	}
	free_kstack(z->kstack_pa);
	memset(z, 0, sizeof(*z));
	kinfo("reaped %s, %lu KiB free\n", name,
	      (unsigned long)(pmm_free_pages() * PAGE_SIZE / 1024));
}

/* Free every zombie that nobody will wait for, except the one we are
 * running on.  A zombie with a parent stays until the parent waits for it
 * (proc_wait_child); a zombie without one is reaped here. */
static void reap_zombies(void)
{
	for (int i = 0; i < MAX_PROCS; i++) {
		struct proc *z = &procs[i];

		if (z->state == PROC_ZOMBIE && z != cur_proc && z->ppid == 0)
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

uint64_t sched_ticks;             /* PIT ticks since boot, 100 Hz */

void sched_tick(void)
{
	sched_ticks++;
	for (int i = 0; i < MAX_PROCS; i++) {
		struct proc *p = &procs[i];

		if (p->state == PROC_BLOCKED && p->why == BLOCK_WAIT &&
		    p->wait_deadline && sched_ticks >= p->wait_deadline) {
			p->wait_expired = true;
			p->state = PROC_RUNNABLE;
		}
	}
	if (cur_proc)
		sched_switch();
}

/* Block the caller until proc_wake_key() names the same address in the same
 * address space, or until the tick count reaches deadline (0: no limit).
 * Returns 1 when woken, 0 when the deadline passed.  The caller must have
 * checked its condition first.  The kernel does not reschedule between the
 * caller's check and this call (interrupts are off in a system call and
 * nothing else runs), so no wake can slip in between them. */
int proc_wait(uint64_t va, uint64_t deadline)
{
	int woken;

	if (!cur_proc)
		return 0;
	cur_proc->wait_va = va;
	cur_proc->wait_deadline = deadline;
	cur_proc->wait_expired = false;
	proc_block(BLOCK_WAIT);
	woken = !cur_proc->wait_expired;
	cur_proc->wait_va = 0;
	cur_proc->wait_deadline = 0;
	cur_proc->wait_expired = false;
	return woken;
}

/* wait for a child of the caller.  pid > 0 names one child; -1 is any.  An
 * exited child gives its pid and exit status (in *status) and is reaped, unless
 * peek is set, when it stays for the next wait.  Returns the pid; 0 if the
 * matching children are all still running; ULX_ENOENT if there is no matching
 * child.  The caller sleeps on ULX_WAIT_CHILDREN between calls. */
int ulx_proc_wait_child(int pid, int *status, int peek)
{
	bool any = false;

	for (int i = 0; i < MAX_PROCS; i++) {
		struct proc *c = &procs[i];

		if (c->state == PROC_UNUSED || c->ppid != cur_proc->pid)
			continue;
		if (pid > 0 && c->pid != pid)
			continue;
		any = true;
		if (c->state == PROC_ZOMBIE) {
			int cpid = c->pid;

			*status = c->exit_status;
			if (!peek)
				reap(c);
			return cpid;
		}
	}
	return any ? 0 : ULX_ENOENT;
}

int proc_wake_key(uint64_t va, int max)
{
	int n = 0;

	for (int i = 0; i < MAX_PROCS && n < max; i++) {
		struct proc *p = &procs[i];

		if (p->state == PROC_BLOCKED && p->why == BLOCK_WAIT &&
		    p->cr3 == cur_proc->cr3 && p->wait_va == va) {
			p->state = PROC_RUNNABLE;
			n++;
		}
	}
	return n;
}

/* A thread: a new process that shares the caller's address space and
 * capabilities and continues the caller's current system call.  Its
 * registers are the caller's, except that rax is 0 (the return value of
 * clone for the child), rsp is child_sp and the FS base is tls. */
/* Lay out a new process's kernel stack so that it resumes through
 * intr_return with a copy of the system call's trap frame, rax 0.  Returns
 * the copy, so the caller can set rsp and anything else. */
static struct trap_frame *resume_from(struct proc *c, const struct trap_frame *parent)
{
	struct trap_frame *tf = (struct trap_frame *)(c->kstack_top - sizeof(*tf));
	uint64_t *ret;

	*tf = *parent;
	tf->rax = 0;
	ret = (uint64_t *)tf - 1;
	ret[0] = (uint64_t)(uintptr_t)intr_return;
	memset(ret - 6, 0, 6 * sizeof(uint64_t));
	c->ksp = (uint64_t)(uintptr_t)(ret - 6);
	return tf;
}

int proc_clone_thread(uint64_t child_sp, uint64_t tls)
{
	struct trap_frame *parent = trap_syscall_frame();
	struct proc *c;
	struct trap_frame *tf;
	uint64_t kpa;

	if (!parent || !cur_proc)
		return ULX_ENOSYS;
	if (child_sp >= USER_LIMIT || tls >= USER_LIMIT)
		return ULX_EINVAL;
	c = free_slot();
	if (!c)
		return ULX_ENOMEM;
	kpa = pmm_alloc_contig(KSTACK_PAGES);
	if (!kpa)
		return ULX_ENOMEM;

	/* The FPU registers still hold the caller's state; save them so the
	 * copy below is current. */
	fpu_save(cur_proc->fpu);
	*c = *cur_proc;                       /* capabilities, mode, state, FPU */
	c->pid = (int)(c - procs) + 1;
	c->ppid = 0;                          /* a thread is not a child */
	c->state = PROC_RUNNABLE;
	c->why = BLOCK_NONE;
	c->exit_status = 0;
	c->q_head = c->q_count = 0;
	c->kstack_pa = kpa;
	c->kstack_top = (uint64_t)(uintptr_t)PHYS_TO_VIRT(kpa) + KSTACK_PAGES * PAGE_SIZE;
	c->fs_base = tls;

	tf = resume_from(c, parent);
	tf->rsp = child_sp;
	return c->pid;
}

/* fork: the child gets a copy of the caller's address space, its mode's
 * copy of the mode state (see the mode's fork hook), and the same
 * capabilities.  It resumes at the same instruction with rax 0.  Returns the
 * child's pid, or a negative error; on error nothing is changed. */
int ulx_proc_fork(void)
{
	struct trap_frame *parent = trap_syscall_frame();
	struct proc *c;
	uint64_t kpa = 0, cr3 = 0;

	if (!parent || !cur_proc)
		return ULX_ENOSYS;
	c = free_slot();
	if (!c)
		return ULX_ENOMEM;
	kpa = pmm_alloc_contig(KSTACK_PAGES);
	cr3 = vm_new_address_space();
	if (!kpa || !cr3 || vm_copy_user(cr3, cur_proc->cr3) < 0)
		goto fail;

	/* As in proc_clone_thread, the FPU registers are the caller's. */
	fpu_save(cur_proc->fpu);
	*c = *cur_proc;
	memset(c->cstate, 0, sizeof(c->cstate));    /* the mode decides what is inherited */
	if (c->compat && c->compat->fork &&
	    c->compat->fork(cur_proc->cstate, c->cstate) < 0)
		goto fail;

	c->pid = (int)(c - procs) + 1;
	c->ppid = cur_proc->pid;
	c->state = PROC_RUNNABLE;
	c->why = BLOCK_NONE;
	c->exit_status = 0;
	c->q_head = c->q_count = 0;
	c->cr3 = cr3;
	c->kstack_pa = kpa;
	c->kstack_top = (uint64_t)(uintptr_t)PHYS_TO_VIRT(kpa) + KSTACK_PAGES * PAGE_SIZE;
	resume_from(c, parent);
	return c->pid;

fail:
	if (cr3)
		vm_destroy(cr3);
	if (kpa)
		free_kstack(kpa);
	memset(c, 0, sizeof(*c));
	return ULX_ENOMEM;
}

/* If the parent of c is blocked waiting for its children, wake it.  This
 * is done here, not by proc_wake_key(), which matches only processes in one
 * address space and so cannot reach a parent from its child. */
static void wake_parent(const struct proc *c)
{
	struct proc *p = proc_by_pid(c->ppid);

	if (p && p->state == PROC_BLOCKED && p->why == BLOCK_WAIT &&
	    p->wait_va == ULX_WAIT_CHILDREN)
		p->state = PROC_RUNNABLE;
}

/* A process that ends becomes a zombie holding its status until its parent
 * waits for it.  Its own children are orphaned: nobody can wait for them now,
 * so they are reaped as soon as they end. */
static void become_zombie(struct proc *p, int status)
{
	p->exit_status = status;
	p->state = PROC_ZOMBIE;
	for (int i = 0; i < MAX_PROCS; i++) {
		if (procs[i].ppid == p->pid)
			procs[i].ppid = 0;
	}
	wake_parent(p);
}

/* exit_group: every other process in the caller's address space becomes a
 * zombie, so it is never scheduled again.  The caller then exits normally. */
void proc_end_sharers(int status)
{
	for (int i = 0; i < MAX_PROCS; i++) {
		struct proc *p = &procs[i];

		if (p == cur_proc || p->state == PROC_UNUSED || p->state == PROC_ZOMBIE)
			continue;
		if (p->cr3 == cur_proc->cr3)
			become_zombie(p, status);
	}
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
	become_zombie(cur_proc, status);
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

/* The registers of a program that has just started: all zero, user code
 * and data selectors, interrupts on, rip and rsp given.  User code runs at
 * IOPL 0; its port access is decided by the I/O bitmap alone. */
static void reset_frame(struct trap_frame *tf, uint64_t entry, uint64_t sp)
{
	memset(tf, 0, sizeof(*tf));
	tf->rip = entry;
	tf->cs = SEL_UCODE;
	tf->ss = SEL_UDATA;
	tf->rflags = RFLAGS_IF | 0x2;
	tf->rsp = sp;
}

/* SSE state of a program that has just started: default x87 control, all
 * SSE exceptions masked. */
static void fpu_defaults(uint8_t *fpu)
{
	memset(fpu, 0, 512);
	fpu[0] = 0x7f;                                 /* FCW: default x87 control */
	fpu[1] = 0x03;
	fpu[24] = 0x80;                                /* MXCSR: default, all masked */
	fpu[25] = 0x1f;
}

/* Lay out the first frame a new process will "return" into. */
static void build_initial_stack(struct proc *p, uint64_t entry, uint64_t sp)
{
	struct trap_frame *tf;
	uint64_t *ret;

	tf = (struct trap_frame *)(p->kstack_top - sizeof(*tf));
	reset_frame(tf, entry, sp);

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
static int load_image(const struct proc *p, uint64_t cr3, const void *elf,
		      size_t len, const struct ulx_exec_args *args,
		      uint64_t *entry, uint64_t *sp)
{
	if (p->compat && p->compat->load)
		return p->compat->load(cr3, elf, len, args, entry, sp);
	return proc_load_elf(cr3, elf, len, entry);
}

/* Build a new address space holding a program.  The stack is mapped first:
 * a mode's loader writes its start-up data there.  On success the address
 * space is in *cr3; on failure nothing is left behind. */
static int build_image(const struct proc *p, const void *elf, size_t len,
		       const struct ulx_exec_args *args,
		       uint64_t *cr3, uint64_t *entry, uint64_t *sp)
{
	uint64_t as = vm_new_address_space();
	int rc = ULX_ENOMEM;

	if (!as)
		return ULX_ENOMEM;
	for (uint64_t va = USER_STACK_TOP - USER_STACK_SIZE;
	     va < USER_STACK_TOP; va += PAGE_SIZE) {
		if (vm_map_user_page(as, va, NULL) < 0)
			goto fail;
	}
	*sp = USER_STACK_TOP - 8;
	if (load_image(p, as, elf, len, args, entry, sp) < 0) {
		rc = ULX_EINVAL;
		goto fail;
	}
	*cr3 = as;
	return 0;

fail:
	vm_destroy(as);
	return rc;
}

int proc_create(const char *name, const void *elf, size_t len,
		bool driver, const char *grants)
{
	struct proc *p = NULL;
	uint64_t entry = 0, kpa = 0, cr3, sp;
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
	fpu_defaults(p->fpu);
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

	rc = build_image(p, elf, len, NULL, &cr3, &entry, &sp);
	if (rc == ULX_EINVAL)
		kwarn("%s: bad program image\n", name);
	if (rc < 0)
		goto fail_slot;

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

/* exec: the caller runs a new program.  The new address space is built
 * first, so a failure leaves the caller running as it was.  Then the other
 * threads of the caller's address space stop, the caller switches to the new
 * image, and the old address space is freed unless a thread still uses it.
 * The caller returns to the new entry point with its registers cleared, so
 * the value returned here is not seen by the new program.  Returns 0, or a
 * negative error. */
int ulx_proc_exec(const void *image, size_t len, const struct ulx_exec_args *args)
{
	struct trap_frame *tf = trap_syscall_frame();
	uint64_t old, cr3, entry, sp;
	int rc;

	if (!tf || !cur_proc)
		return ULX_ENOSYS;
	rc = build_image(cur_proc, image, len, args, &cr3, &entry, &sp);
	if (rc < 0)
		return rc;

	old = cur_proc->cr3;
	proc_end_sharers(0);
	cur_proc->cr3 = cr3;
	cur_proc->fs_base = 0;
	arch_set_fs_base(0);
	fpu_defaults(cur_proc->fpu);
	fpu_restore(cur_proc->fpu);          /* the live registers too */
	reset_frame(tf, entry, sp);
	vm_switch(cr3);
	if (!cr3_used(old, NULL))
		vm_destroy(old);
	return 0;
}
