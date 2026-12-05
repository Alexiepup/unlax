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
#define NR_mmap           9
#define NR_mprotect      10
#define NR_munmap        11
#define NR_brk           12
#define NR_rt_sigaction  13
#define NR_rt_sigprocmask 14
#define NR_ioctl         16
#define NR_writev        20
#define NR_getpid        39
#define NR_exit          60
#define NR_uname         63
#define NR_arch_prctl   158
#define NR_set_tid_addr 218
#define NR_exit_group   231

static long linux_syscall(long nr, long a0, long a1, long a2,
			  long a3, long a4, long a5)
{
	switch (nr) {
	case NR_read:           return lx_read(a0, a1, a2);
	case NR_write:          return lx_write(a0, a1, a2);
	case NR_writev:         return lx_writev(a0, a1, a2);
	case NR_ioctl:          return lx_ioctl(a0, a1, a2);
	case NR_mmap:           return lx_mmap(a0, a1, a2, a3, a4, a5);
	case NR_mprotect:       return lx_mprotect(a0, a1, a2);
	case NR_munmap:         return lx_munmap(a0, a1);
	case NR_brk:            return lx_brk(a0);
	case NR_arch_prctl:     return lx_arch_prctl(a0, a1);
	case NR_rt_sigaction:   return lx_rt_sigaction(a0, a1, a2, a3);
	case NR_rt_sigprocmask: return lx_rt_sigprocmask(a0, a1, a2, a3);
	case NR_set_tid_addr:
	case NR_getpid:         return ulx_current_pid();
	case NR_uname:          return lx_uname(a0);
	case NR_exit:
	case NR_exit_group:
		ulx_proc_exit((int)a0);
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
