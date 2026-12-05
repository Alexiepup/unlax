// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * syscall.c - the system call table and user-memory access.
 *
 * Core calls (numbers below SYS_BOLT_BASE) are fixed in this file.  A
 * bolt adds calls through ulx_syscall_register() while it is being loaded;
 * the kernel refuses that call from anything but a bolt.
 *
 * User pointers are never dereferenced directly: copy_from_user() and
 * copy_to_user() walk the caller's page tables one page at a time.
 */
#include <ulx/kernel.h>
#include "kern.h"
#include <ulx/module.h>

#define SYS_TABLE_SIZE SYS_BOLT_LIMIT

typedef long (*sys_fn)(long, long, long, long, long, long);

struct sys_entry {
	sys_fn fn;
	const char *name;
};

static struct sys_entry sys_table[SYS_TABLE_SIZE];

/* ---- user memory ---- */

static int copy_from_user(void *dst, uint64_t uaddr, size_t len)
{
	uint8_t *d = dst;

	if (uaddr >= USER_LIMIT || len > USER_LIMIT - uaddr)
		return -1;
	while (len) {
		uint64_t pa = vm_translate(cur_proc->cr3, uaddr);
		size_t chunk = PAGE_SIZE - (uaddr & (PAGE_SIZE - 1));
		if (!pa)
			return -1;
		if (chunk > len)
			chunk = len;
		memcpy(d, PHYS_TO_VIRT(pa), chunk);
		d += chunk;
		uaddr += chunk;
		len -= chunk;
	}
	return 0;
}

static int copy_to_user(uint64_t uaddr, const void *src, size_t len)
{
	const uint8_t *s = src;

	if (uaddr >= USER_LIMIT || len > USER_LIMIT - uaddr)
		return -1;
	while (len) {
		uint64_t pa = vm_translate(cur_proc->cr3, uaddr);
		size_t chunk = PAGE_SIZE - (uaddr & (PAGE_SIZE - 1));
		if (!pa)
			return -1;
		if (chunk > len)
			chunk = len;
		memcpy(PHYS_TO_VIRT(pa), s, chunk);
		s += chunk;
		uaddr += chunk;
		len -= chunk;
	}
	return 0;
}

/* For modes (see compat.c): copies on behalf of the calling process. */
int ulx_user_copy_in(void *dst, uint64_t uaddr, size_t len)
{
	return copy_from_user(dst, uaddr, len);
}

int ulx_user_copy_out(uint64_t uaddr, const void *src, size_t len)
{
	return copy_to_user(uaddr, src, len);
}

/* Copy a NUL-terminated string of at most max-1 bytes from user space. */
static int copy_string_from_user(char *dst, uint64_t uaddr, size_t max)
{
	for (size_t i = 0; i < max; i++) {
		if (copy_from_user(&dst[i], uaddr + i, 1) < 0)
			return -1;
		if (dst[i] == '\0')
			return 0;
	}
	dst[max - 1] = '\0';
	return -1;   /* too long */
}

/* ---- core calls ---- */

static long sys_exit(long status, long a1, long a2, long a3, long a4, long a5)
{
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	proc_exit((int)status);
}

static long sys_yield(long a0, long a1, long a2, long a3, long a4, long a5)
{
	(void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	sched_yield();
	return 0;
}

static long sys_getpid(long a0, long a1, long a2, long a3, long a4, long a5)
{
	(void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	return cur_proc->pid;
}

static long sys_console_write(long uaddr, long len, long a2, long a3,
			      long a4, long a5)
{
	char buf[128];
	long done = 0;

	(void)a2; (void)a3; (void)a4; (void)a5;
	if (len < 0)
		return ULX_EINVAL;
	while (done < len) {
		size_t n = (size_t)(len - done) < sizeof(buf)
			   ? (size_t)(len - done) : sizeof(buf);
		if (copy_from_user(buf, (uint64_t)uaddr + done, n) < 0)
			return ULX_EINVAL;
		for (size_t i = 0; i < n; i++)
			console_putc(buf[i]);
		done += n;
	}
	return done;
}

static long sys_ipc_send(long dst, long uaddr, long len, long a3,
			 long a4, long a5)
{
	uint8_t buf[IPC_MSG_MAX];

	(void)a3; (void)a4; (void)a5;
	if (len < 0 || len > IPC_MSG_MAX)
		return ULX_EINVAL;
	if (copy_from_user(buf, (uint64_t)uaddr, (size_t)len) < 0)
		return ULX_EINVAL;
	return ipc_send((int)dst, buf, (size_t)len);
}

static long sys_ipc_recv(long uaddr, long maxlen, long usrc, long a3,
			 long a4, long a5)
{
	uint8_t buf[IPC_MSG_MAX];
	int src = -1;
	long n;

	(void)a3; (void)a4; (void)a5;
	if (maxlen < 0)
		return ULX_EINVAL;
	if (maxlen > IPC_MSG_MAX)
		maxlen = IPC_MSG_MAX;
	n = ipc_recv(buf, (size_t)maxlen, &src);
	if (copy_to_user((uint64_t)uaddr, buf, (size_t)n) < 0)
		return ULX_EINVAL;
	if (usrc && copy_to_user((uint64_t)usrc, &src, sizeof(src)) < 0)
		return ULX_EINVAL;
	return n;
}

static long sys_svc_register(long uname, long a1, long a2, long a3,
			     long a4, long a5)
{
	char name[SVC_NAME_MAX];

	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	if (copy_string_from_user(name, (uint64_t)uname, sizeof(name)) < 0)
		return ULX_EINVAL;
	return svc_register(name);
}

static long sys_svc_lookup(long uname, long a1, long a2, long a3,
			   long a4, long a5)
{
	char name[SVC_NAME_MAX];

	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	if (copy_string_from_user(name, (uint64_t)uname, sizeof(name)) < 0)
		return ULX_EINVAL;
	return svc_lookup(name);
}

/* IRQ lines are capabilities: a process may use only the lines its
 * boot manifest names. */
static bool irq_granted(long irq)
{
	return irq >= 0 && irq < 16 && (cur_proc->irq_mask & (1u << irq));
}

static long sys_irq_wait(long irq, long a1, long a2, long a3, long a4, long a5)
{
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	if (!irq_granted(irq))
		return ULX_EPERM;
	return irq_wait_user((unsigned)irq);
}

static long sys_irq_enable(long irq, long a1, long a2, long a3, long a4, long a5)
{
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	if (!irq_granted(irq))
		return ULX_EPERM;
	irq_enable_line((unsigned)irq);
	return 0;
}

/* Map a granted range of physical device memory into the caller. */
static bool mem_granted(uint64_t phys, uint64_t len)
{
	for (unsigned i = 0; i < cur_proc->nmem; i++) {
		const struct mem_grant *g = &cur_proc->mem[i];
		if (phys >= g->lo && phys <= g->hi && len - 1 <= g->hi - phys)
			return true;
	}
	return false;
}

static long sys_mmio_map(long phys, long len, long a2, long a3, long a4, long a5)
{
	uint64_t va;

	(void)a2; (void)a3; (void)a4; (void)a5;
	if (len <= 0 || (phys & (PAGE_SIZE - 1)) || (len & (PAGE_SIZE - 1)))
		return ULX_EINVAL;
	if (!mem_granted((uint64_t)phys, (uint64_t)len))
		return ULX_EPERM;
	va = cur_proc->mmio_next;
	if ((uint64_t)len > USER_LIMIT - va)
		return ULX_ENOMEM;
	for (long off = 0; off < len; off += PAGE_SIZE) {
		if (vm_map(cur_proc->cr3, va + off, (uint64_t)phys + off,
			   PTE_U | PTE_W | PTE_PCD | PTE_PWT | PTE_DEV) < 0)
			return ULX_ENOMEM;
	}
	cur_proc->mmio_next = va + (uint64_t)len;
	return (long)va;
}

/* Unload a bolt or driver by name.  Only driver processes may do this. */
static long sys_module_unload(long uname, long a1, long a2, long a3, long a4, long a5)
{
	char name[ULX_MODULE_NAME_MAX];

	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	if (!cur_proc->driver)
		return ULX_EPERM;
	if (copy_string_from_user(name, (uint64_t)uname, sizeof(name)) < 0)
		return ULX_EINVAL;
	return module_unload(name);
}

/* ---- table management ---- */

static void core_set(int nr, sys_fn fn, const char *name)
{
	sys_table[nr].fn = fn;
	sys_table[nr].name = name;
}

void syscall_init(void)
{
	syscall_msr_init();

	core_set(SYS_EXIT,          sys_exit,          "exit");
	core_set(SYS_YIELD,         sys_yield,         "yield");
	core_set(SYS_GETPID,        sys_getpid,        "getpid");
	core_set(SYS_CONSOLE_WRITE, sys_console_write, "console_write");
	core_set(SYS_IPC_SEND,      sys_ipc_send,      "ipc_send");
	core_set(SYS_IPC_RECV,      sys_ipc_recv,      "ipc_recv");
	core_set(SYS_SVC_REGISTER,  sys_svc_register,  "svc_register");
	core_set(SYS_SVC_LOOKUP,    sys_svc_lookup,    "svc_lookup");
	core_set(SYS_IRQ_WAIT,      sys_irq_wait,      "irq_wait");
	core_set(SYS_IRQ_ENABLE,    sys_irq_enable,    "irq_enable");
	core_set(SYS_MMIO_MAP,      sys_mmio_map,      "mmio_map");
	core_set(SYS_MODULE_UNLOAD, sys_module_unload, "module_unload");
}

int syscall_bolt_register(int nr, ulx_syscall_fn fn, const char *name)
{
	if (nr < SYS_BOLT_BASE || nr >= SYS_BOLT_LIMIT)
		return -1;
	if (sys_table[nr].fn)
		return -1;
	sys_table[nr].fn = (sys_fn)fn;
	sys_table[nr].name = name;
	return nr;
}

void syscall_bolt_unregister(int nr)
{
	if (nr >= SYS_BOLT_BASE && nr < SYS_BOLT_LIMIT) {
		sys_table[nr].fn = NULL;
		sys_table[nr].name = NULL;
	}
}

long syscall_dispatch(unsigned nr, long a0, long a1, long a2,
		      long a3, long a4, long a5)
{
	/* A process in a compatibility mode gets the mode's table, and the
	 * core and bolt tables are not consulted for it at all.  A bolt may
	 * have extended the mode for this call (ulx_compat_extend). */
	if (cur_proc->compat) {
		ulx_compat_ext_fn ext = compat_extension(cur_proc->compat, (long)nr);

		if (ext)
			return ext(a0, a1, a2, a3, a4, a5);
		return cur_proc->compat->syscall((long)nr, a0, a1, a2, a3, a4, a5);
	}
	if (nr >= SYS_TABLE_SIZE || !sys_table[nr].fn)
		return ULX_ENOSYS;
	return sys_table[nr].fn(a0, a1, a2, a3, a4, a5);
}

/* Bolts register syscalls from their init function.  Other module kinds
 * may not change the syscall table. */
int module_loading_kind(void);   /* module.c */

int ulx_syscall_register(int nr, ulx_syscall_fn fn, const char *name)
{
	if (module_loading_kind() != ULX_BOLT)
		return -1;
	nr = syscall_bolt_register(nr, fn, name);
	if (nr >= 0)
		module_note_syscall(nr);
	return nr;
}
