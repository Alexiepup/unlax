// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * mode.c - the "linux" compatibility mode.
 *
 * Programs built for the Linux x86_64 system call ABI run under this mode
 * (compat=linux in the boot manifest).  The ABI is the one the Linux tree
 * publishes in arch/x86/entry/syscalls/syscall_64.tbl: the call number goes
 * in %rax, arguments in %rdi %rsi %rdx %r10 %r8 %r9, the result comes back
 * in %rax, and an error is -errno.
 *
 * This file holds the dispatch table.  Each call is implemented in the file
 * named by its group (see linux.h).  Calls not listed return -ENOSYS, as
 * Linux does for unknown numbers.
 */
#include "linux.h"

#define NR_read           0
#define NR_write          1
#define NR_open           2
#define NR_close          3
#define NR_stat           4
#define NR_fstat          5
#define NR_lstat          6
#define NR_lseek          8
#define NR_mmap           9
#define NR_mprotect      10
#define NR_munmap        11
#define NR_brk           12
#define NR_rt_sigaction  13
#define NR_rt_sigprocmask 14
#define NR_ioctl         16
#define NR_writev        20
#define NR_access        21
#define NR_nanosleep      35
#define NR_sched_yield    24
#define NR_getpid        39
#define NR_clone         56
#define NR_exit          60
#define NR_uname         63
#define NR_sched_getaffinity 204
#define NR_arch_prctl   158
#define NR_gettid       186
#define NR_futex        202
#define NR_set_tid_addr 218
#define NR_getdents64   217
#define NR_clock_gettime 228
#define NR_exit_group   231
#define NR_set_robust_list 273
#define NR_openat       257
#define NR_newfstatat   262
#define NR_faccessat    269
#define NR_clone3       435

/* The block is made by the first thread of the process to need it, which is
 * the process's first thread: a thread can only be made by one that has
 * already asked for it (clone calls lx_mm first). */
struct lx_mm *lx_mm(void)
{
	uint64_t *st = ulx_proc_state();

	if (!st[ST_MM]) {
		struct lx_mm *m = ulx_alloc_pages(1);

		if (!m)
			return NULL;
		m->tgid = ulx_current_pid();
		st[ST_MM] = (uint64_t)(uintptr_t)m;
	}
	return (struct lx_mm *)(uintptr_t)st[ST_MM];
}

static long linux_syscall(long nr, long a0, long a1, long a2,
			  long a3, long a4, long a5)
{
	switch (nr) {
	case NR_read:           return lx_read(a0, a1, a2);
	case NR_write:          return lx_write(a0, a1, a2);
	case NR_open:           return lx_openat(LX_AT_FDCWD, a0, a1, a2);
	case NR_openat:         return lx_openat(a0, a1, a2, a3);
	case NR_close:          return lx_close(a0);
	case NR_stat:           return lx_newfstatat(LX_AT_FDCWD, a0, a1, 0);
	case NR_lstat:          return lx_newfstatat(LX_AT_FDCWD, a0, a1, 0);
	case NR_fstat:          return lx_fstat(a0, a1);
	case NR_newfstatat:     return lx_newfstatat(a0, a1, a2, a3);
	case NR_lseek:          return lx_lseek(a0, a1, a2);
	case NR_access:         return lx_faccessat(LX_AT_FDCWD, a0, a1);
	case NR_faccessat:      return lx_faccessat(a0, a1, a2);
	case NR_getdents64:     return lx_getdents64(a0, a1, a2);
	case NR_writev:         return lx_writev(a0, a1, a2);
	case NR_ioctl:          return lx_ioctl(a0, a1, a2);
	case NR_mmap:           return lx_mmap(a0, a1, a2, a3, a4, a5);
	case NR_mprotect:       return lx_mprotect(a0, a1, a2);
	case NR_munmap:         return lx_munmap(a0, a1);
	case NR_brk:            return lx_brk(a0);
	case NR_arch_prctl:     return lx_arch_prctl(a0, a1);
	case NR_rt_sigaction:   return lx_rt_sigaction(a0, a1, a2, a3);
	case NR_rt_sigprocmask: return lx_rt_sigprocmask(a0, a1, a2, a3);
	case NR_clone:          return lx_clone(a0, a1, a2, a3, a4);
	case NR_clone3:         return lx_clone3(a0, a1);
	case NR_set_tid_addr:   return lx_set_tid_address(a0);
	case NR_gettid:         return ulx_current_pid();
	case NR_getpid:         return lx_getpid();
	case NR_futex:          return lx_futex(a0, a1, a2, a3, a4, a5);
	case NR_sched_yield:    return lx_sched_yield();
	case NR_sched_getaffinity: return lx_sched_getaffinity(a0, a1, a2);
	case NR_set_robust_list: return lx_set_robust_list(a0, a1);
	case NR_nanosleep:      return lx_nanosleep(a0, a1);
	case NR_clock_gettime:  return lx_clock_gettime(a0, a1);
	case NR_uname:          return lx_uname(a0);
	case NR_exit:           return lx_exit(a0);
	case NR_exit_group:     return lx_exit_group(a0);
	default:
		return ULX_ENOSYS;
	}
}

static const struct ulx_compat linux_mode = {
	.name    = "linux",
	.load    = lx_load,
	.syscall = linux_syscall,
};

static int linux_init(void)
{
	return ulx_compat_register(&linux_mode) == 0 ? 0 : -1;
}

ULX_MODULE(ULX_BOLT, "linux-compat", linux_init, NULL);
