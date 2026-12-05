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


struct lx_mm *lx_mm(void)
{
	uint64_t *st = ulx_proc_state();

	if (!st[ST_MM]) {
		void *m = ulx_alloc_pages(1);

		if (!m)
			return NULL;
		st[ST_MM] = (uint64_t)(uintptr_t)m;
	}
	return (struct lx_mm *)(uintptr_t)st[ST_MM];
}

/* A call the mode does not implement returns -ENOSYS.  Each number is
 * reported once, so a program that uses an unimplemented call shows which. */
void lx_note_unimplemented(long nr)
{
	static uint8_t seen[512 / 8];

	if (nr < 0 || nr >= 512) {
		kwarn("linux: system call %ld is not implemented\n", nr);
		return;
	}
	if (seen[nr / 8] & (1u << (nr % 8)))
		return;
	seen[nr / 8] |= (uint8_t)(1u << (nr % 8));
	kwarn("linux: system call %ld is not implemented\n", nr);
}

static long linux_syscall(long nr, long a0, long a1, long a2,
			  long a3, long a4, long a5)
{
	switch (nr) {
	case NR_read:           return lx_read(a0, a1, a2);
	case NR_pread64:        return lx_vfs_pread(a0, a1, a2, a3);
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
	case NR_fcntl:          return lx_fcntl(a0, a1, a2);
	case NR_flock:          return lx_flock(a0, a1);
	case NR_ftruncate:      return lx_ftruncate(a0, a1);
	case NR_fallocate:      return lx_fallocate(a0, a1, a2, a3);
	case NR_mkdir:          return lx_mkdir(a0, a1);
	case NR_unlink:         return lx_unlink(a0);
	case NR_readlink:       return lx_readlink(LX_AT_FDCWD, a0, a1, a2);
	case NR_getcwd:         return lx_getcwd(a0, a1);
	case NR_madvise:        return lx_madvise(a0, a1, a2);
	case NR_prctl:          return lx_prctl(a0);
	case NR_prlimit64:      return lx_prlimit64(a1, a3);
	case NR_getrandom:      return lx_getrandom(a0, a1, a2);
	/* The mode runs as root, on the one CPU, at one priority. */
	case NR_getuid:
	case NR_getgid:
	case NR_geteuid:
	case NR_getegid:
		return 0;
	case NR_sched_setaffinity:
	case NR_sched_setscheduler:
	case NR_setpriority:
		return 0;                  /* accepted; scheduling is unchanged */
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
	case NR_set_tid_address:
	case NR_getpid:         return ulx_current_pid();
	case NR_uname:          return lx_uname(a0);
	case NR_exit:
	case NR_exit_group:
		ulx_proc_exit((int)a0);
	case NR_poll: return lx_poll(a0, a1, a2, a3, a4, a5);
	case NR_rt_sigreturn: return lx_rt_sigreturn(a0, a1, a2, a3, a4, a5);
	case NR_pwrite64: return lx_pwrite64(a0, a1, a2, a3, a4, a5);
	case NR_readv: return lx_readv(a0, a1, a2, a3, a4, a5);
	case NR_pipe: return lx_pipe(a0, a1, a2, a3, a4, a5);
	case NR_select: return lx_select(a0, a1, a2, a3, a4, a5);
	case NR_sched_yield: return lx_sched_yield(a0, a1, a2, a3, a4, a5);
	case NR_mremap: return lx_mremap(a0, a1, a2, a3, a4, a5);
	case NR_msync: return lx_msync(a0, a1, a2, a3, a4, a5);
	case NR_mincore: return lx_mincore(a0, a1, a2, a3, a4, a5);
	case NR_shmget: return lx_shmget(a0, a1, a2, a3, a4, a5);
	case NR_shmat: return lx_shmat(a0, a1, a2, a3, a4, a5);
	case NR_shmctl: return lx_shmctl(a0, a1, a2, a3, a4, a5);
	case NR_dup: return lx_dup(a0, a1, a2, a3, a4, a5);
	case NR_dup2: return lx_dup2(a0, a1, a2, a3, a4, a5);
	case NR_pause: return lx_pause(a0, a1, a2, a3, a4, a5);
	case NR_nanosleep: return lx_nanosleep(a0, a1, a2, a3, a4, a5);
	case NR_getitimer: return lx_getitimer(a0, a1, a2, a3, a4, a5);
	case NR_alarm: return lx_alarm(a0, a1, a2, a3, a4, a5);
	case NR_setitimer: return lx_setitimer(a0, a1, a2, a3, a4, a5);
	case NR_sendfile: return lx_sendfile(a0, a1, a2, a3, a4, a5);
	case NR_socket: return lx_socket(a0, a1, a2, a3, a4, a5);
	case NR_connect: return lx_connect(a0, a1, a2, a3, a4, a5);
	case NR_accept: return lx_accept(a0, a1, a2, a3, a4, a5);
	case NR_sendto: return lx_sendto(a0, a1, a2, a3, a4, a5);
	case NR_recvfrom: return lx_recvfrom(a0, a1, a2, a3, a4, a5);
	case NR_sendmsg: return lx_sendmsg(a0, a1, a2, a3, a4, a5);
	case NR_recvmsg: return lx_recvmsg(a0, a1, a2, a3, a4, a5);
	case NR_shutdown: return lx_shutdown(a0, a1, a2, a3, a4, a5);
	case NR_bind: return lx_bind(a0, a1, a2, a3, a4, a5);
	case NR_listen: return lx_listen(a0, a1, a2, a3, a4, a5);
	case NR_getsockname: return lx_getsockname(a0, a1, a2, a3, a4, a5);
	case NR_getpeername: return lx_getpeername(a0, a1, a2, a3, a4, a5);
	case NR_socketpair: return lx_socketpair(a0, a1, a2, a3, a4, a5);
	case NR_setsockopt: return lx_setsockopt(a0, a1, a2, a3, a4, a5);
	case NR_getsockopt: return lx_getsockopt(a0, a1, a2, a3, a4, a5);
	case NR_clone: return lx_clone(a0, a1, a2, a3, a4, a5);
	case NR_fork: return lx_fork(a0, a1, a2, a3, a4, a5);
	case NR_vfork: return lx_vfork(a0, a1, a2, a3, a4, a5);
	case NR_execve: return lx_execve(a0, a1, a2, a3, a4, a5);
	case NR_wait4: return lx_wait4(a0, a1, a2, a3, a4, a5);
	case NR_kill: return lx_kill(a0, a1, a2, a3, a4, a5);
	case NR_semget: return lx_semget(a0, a1, a2, a3, a4, a5);
	case NR_semop: return lx_semop(a0, a1, a2, a3, a4, a5);
	case NR_semctl: return lx_semctl(a0, a1, a2, a3, a4, a5);
	case NR_shmdt: return lx_shmdt(a0, a1, a2, a3, a4, a5);
	case NR_msgget: return lx_msgget(a0, a1, a2, a3, a4, a5);
	case NR_msgsnd: return lx_msgsnd(a0, a1, a2, a3, a4, a5);
	case NR_msgrcv: return lx_msgrcv(a0, a1, a2, a3, a4, a5);
	case NR_msgctl: return lx_msgctl(a0, a1, a2, a3, a4, a5);
	case NR_fsync: return lx_fsync(a0, a1, a2, a3, a4, a5);
	case NR_fdatasync: return lx_fdatasync(a0, a1, a2, a3, a4, a5);
	case NR_truncate: return lx_truncate(a0, a1, a2, a3, a4, a5);
	case NR_getdents: return lx_getdents(a0, a1, a2, a3, a4, a5);
	case NR_chdir: return lx_chdir(a0, a1, a2, a3, a4, a5);
	case NR_fchdir: return lx_fchdir(a0, a1, a2, a3, a4, a5);
	case NR_rename: return lx_rename(a0, a1, a2, a3, a4, a5);
	case NR_rmdir: return lx_rmdir(a0, a1, a2, a3, a4, a5);
	case NR_creat: return lx_creat(a0, a1, a2, a3, a4, a5);
	case NR_link: return lx_link(a0, a1, a2, a3, a4, a5);
	case NR_symlink: return lx_symlink(a0, a1, a2, a3, a4, a5);
	case NR_chmod: return lx_chmod(a0, a1, a2, a3, a4, a5);
	case NR_fchmod: return lx_fchmod(a0, a1, a2, a3, a4, a5);
	case NR_chown: return lx_chown(a0, a1, a2, a3, a4, a5);
	case NR_fchown: return lx_fchown(a0, a1, a2, a3, a4, a5);
	case NR_lchown: return lx_lchown(a0, a1, a2, a3, a4, a5);
	case NR_umask: return lx_umask(a0, a1, a2, a3, a4, a5);
	case NR_gettimeofday: return lx_gettimeofday(a0, a1, a2, a3, a4, a5);
	case NR_getrlimit: return lx_getrlimit(a0, a1, a2, a3, a4, a5);
	case NR_getrusage: return lx_getrusage(a0, a1, a2, a3, a4, a5);
	case NR_sysinfo: return lx_sysinfo(a0, a1, a2, a3, a4, a5);
	case NR_times: return lx_times(a0, a1, a2, a3, a4, a5);
	case NR_ptrace: return lx_ptrace(a0, a1, a2, a3, a4, a5);
	case NR_syslog: return lx_syslog(a0, a1, a2, a3, a4, a5);
	case NR_setuid: return lx_setuid(a0, a1, a2, a3, a4, a5);
	case NR_setgid: return lx_setgid(a0, a1, a2, a3, a4, a5);
	case NR_setpgid: return lx_setpgid(a0, a1, a2, a3, a4, a5);
	case NR_getppid: return lx_getppid(a0, a1, a2, a3, a4, a5);
	case NR_getpgrp: return lx_getpgrp(a0, a1, a2, a3, a4, a5);
	case NR_setsid: return lx_setsid(a0, a1, a2, a3, a4, a5);
	case NR_setreuid: return lx_setreuid(a0, a1, a2, a3, a4, a5);
	case NR_setregid: return lx_setregid(a0, a1, a2, a3, a4, a5);
	case NR_getgroups: return lx_getgroups(a0, a1, a2, a3, a4, a5);
	case NR_setgroups: return lx_setgroups(a0, a1, a2, a3, a4, a5);
	case NR_setresuid: return lx_setresuid(a0, a1, a2, a3, a4, a5);
	case NR_getresuid: return lx_getresuid(a0, a1, a2, a3, a4, a5);
	case NR_setresgid: return lx_setresgid(a0, a1, a2, a3, a4, a5);
	case NR_getresgid: return lx_getresgid(a0, a1, a2, a3, a4, a5);
	case NR_getpgid: return lx_getpgid(a0, a1, a2, a3, a4, a5);
	case NR_setfsuid: return lx_setfsuid(a0, a1, a2, a3, a4, a5);
	case NR_setfsgid: return lx_setfsgid(a0, a1, a2, a3, a4, a5);
	case NR_getsid: return lx_getsid(a0, a1, a2, a3, a4, a5);
	case NR_capget: return lx_capget(a0, a1, a2, a3, a4, a5);
	case NR_capset: return lx_capset(a0, a1, a2, a3, a4, a5);
	case NR_rt_sigpending: return lx_rt_sigpending(a0, a1, a2, a3, a4, a5);
	case NR_rt_sigtimedwait: return lx_rt_sigtimedwait(a0, a1, a2, a3, a4, a5);
	case NR_rt_sigqueueinfo: return lx_rt_sigqueueinfo(a0, a1, a2, a3, a4, a5);
	case NR_rt_sigsuspend: return lx_rt_sigsuspend(a0, a1, a2, a3, a4, a5);
	case NR_sigaltstack: return lx_sigaltstack(a0, a1, a2, a3, a4, a5);
	case NR_utime: return lx_utime(a0, a1, a2, a3, a4, a5);
	case NR_mknod: return lx_mknod(a0, a1, a2, a3, a4, a5);
	case NR_uselib: return lx_uselib(a0, a1, a2, a3, a4, a5);
	case NR_personality: return lx_personality(a0, a1, a2, a3, a4, a5);
	case NR_ustat: return lx_ustat(a0, a1, a2, a3, a4, a5);
	case NR_statfs: return lx_statfs(a0, a1, a2, a3, a4, a5);
	case NR_fstatfs: return lx_fstatfs(a0, a1, a2, a3, a4, a5);
	case NR_sysfs: return lx_sysfs(a0, a1, a2, a3, a4, a5);
	case NR_getpriority: return lx_getpriority(a0, a1, a2, a3, a4, a5);
	case NR_sched_setparam: return lx_sched_setparam(a0, a1, a2, a3, a4, a5);
	case NR_sched_getparam: return lx_sched_getparam(a0, a1, a2, a3, a4, a5);
	case NR_sched_getscheduler: return lx_sched_getscheduler(a0, a1, a2, a3, a4, a5);
	case NR_sched_get_priority_max: return lx_sched_get_priority_max(a0, a1, a2, a3, a4, a5);
	case NR_sched_get_priority_min: return lx_sched_get_priority_min(a0, a1, a2, a3, a4, a5);
	case NR_sched_rr_get_interval: return lx_sched_rr_get_interval(a0, a1, a2, a3, a4, a5);
	case NR_mlock: return lx_mlock(a0, a1, a2, a3, a4, a5);
	case NR_munlock: return lx_munlock(a0, a1, a2, a3, a4, a5);
	case NR_mlockall: return lx_mlockall(a0, a1, a2, a3, a4, a5);
	case NR_munlockall: return lx_munlockall(a0, a1, a2, a3, a4, a5);
	case NR_vhangup: return lx_vhangup(a0, a1, a2, a3, a4, a5);
	case NR_modify_ldt: return lx_modify_ldt(a0, a1, a2, a3, a4, a5);
	case NR_pivot_root: return lx_pivot_root(a0, a1, a2, a3, a4, a5);
	case NR__sysctl: return lx__sysctl(a0, a1, a2, a3, a4, a5);
	case NR_adjtimex: return lx_adjtimex(a0, a1, a2, a3, a4, a5);
	case NR_setrlimit: return lx_setrlimit(a0, a1, a2, a3, a4, a5);
	case NR_chroot: return lx_chroot(a0, a1, a2, a3, a4, a5);
	case NR_sync: return lx_sync(a0, a1, a2, a3, a4, a5);
	case NR_acct: return lx_acct(a0, a1, a2, a3, a4, a5);
	case NR_settimeofday: return lx_settimeofday(a0, a1, a2, a3, a4, a5);
	case NR_mount: return lx_mount(a0, a1, a2, a3, a4, a5);
	case NR_umount2: return lx_umount2(a0, a1, a2, a3, a4, a5);
	case NR_swapon: return lx_swapon(a0, a1, a2, a3, a4, a5);
	case NR_swapoff: return lx_swapoff(a0, a1, a2, a3, a4, a5);
	case NR_reboot: return lx_reboot(a0, a1, a2, a3, a4, a5);
	case NR_sethostname: return lx_sethostname(a0, a1, a2, a3, a4, a5);
	case NR_setdomainname: return lx_setdomainname(a0, a1, a2, a3, a4, a5);
	case NR_iopl: return lx_iopl(a0, a1, a2, a3, a4, a5);
	case NR_ioperm: return lx_ioperm(a0, a1, a2, a3, a4, a5);
	case NR_create_module: return lx_create_module(a0, a1, a2, a3, a4, a5);
	case NR_init_module: return lx_init_module(a0, a1, a2, a3, a4, a5);
	case NR_delete_module: return lx_delete_module(a0, a1, a2, a3, a4, a5);
	case NR_get_kernel_syms: return lx_get_kernel_syms(a0, a1, a2, a3, a4, a5);
	case NR_query_module: return lx_query_module(a0, a1, a2, a3, a4, a5);
	case NR_quotactl: return lx_quotactl(a0, a1, a2, a3, a4, a5);
	case NR_nfsservctl: return lx_nfsservctl(a0, a1, a2, a3, a4, a5);
	case NR_getpmsg: return lx_getpmsg(a0, a1, a2, a3, a4, a5);
	case NR_putpmsg: return lx_putpmsg(a0, a1, a2, a3, a4, a5);
	case NR_afs_syscall: return lx_afs_syscall(a0, a1, a2, a3, a4, a5);
	case NR_tuxcall: return lx_tuxcall(a0, a1, a2, a3, a4, a5);
	case NR_security: return lx_security(a0, a1, a2, a3, a4, a5);
	case NR_gettid: return lx_gettid(a0, a1, a2, a3, a4, a5);
	case NR_readahead: return lx_readahead(a0, a1, a2, a3, a4, a5);
	case NR_setxattr: return lx_setxattr(a0, a1, a2, a3, a4, a5);
	case NR_lsetxattr: return lx_lsetxattr(a0, a1, a2, a3, a4, a5);
	case NR_fsetxattr: return lx_fsetxattr(a0, a1, a2, a3, a4, a5);
	case NR_getxattr: return lx_getxattr(a0, a1, a2, a3, a4, a5);
	case NR_lgetxattr: return lx_lgetxattr(a0, a1, a2, a3, a4, a5);
	case NR_fgetxattr: return lx_fgetxattr(a0, a1, a2, a3, a4, a5);
	case NR_listxattr: return lx_listxattr(a0, a1, a2, a3, a4, a5);
	case NR_llistxattr: return lx_llistxattr(a0, a1, a2, a3, a4, a5);
	case NR_flistxattr: return lx_flistxattr(a0, a1, a2, a3, a4, a5);
	case NR_removexattr: return lx_removexattr(a0, a1, a2, a3, a4, a5);
	case NR_lremovexattr: return lx_lremovexattr(a0, a1, a2, a3, a4, a5);
	case NR_fremovexattr: return lx_fremovexattr(a0, a1, a2, a3, a4, a5);
	case NR_tkill: return lx_tkill(a0, a1, a2, a3, a4, a5);
	case NR_time: return lx_time(a0, a1, a2, a3, a4, a5);
	case NR_futex: return lx_futex(a0, a1, a2, a3, a4, a5);
	case NR_sched_getaffinity: return lx_sched_getaffinity(a0, a1, a2, a3, a4, a5);
	case NR_set_thread_area: return lx_set_thread_area(a0, a1, a2, a3, a4, a5);
	case NR_io_setup: return lx_io_setup(a0, a1, a2, a3, a4, a5);
	case NR_io_destroy: return lx_io_destroy(a0, a1, a2, a3, a4, a5);
	case NR_io_getevents: return lx_io_getevents(a0, a1, a2, a3, a4, a5);
	case NR_io_submit: return lx_io_submit(a0, a1, a2, a3, a4, a5);
	case NR_io_cancel: return lx_io_cancel(a0, a1, a2, a3, a4, a5);
	case NR_get_thread_area: return lx_get_thread_area(a0, a1, a2, a3, a4, a5);
	case NR_lookup_dcookie: return lx_lookup_dcookie(a0, a1, a2, a3, a4, a5);
	case NR_epoll_create: return lx_epoll_create(a0, a1, a2, a3, a4, a5);
	case NR_epoll_ctl_old: return lx_epoll_ctl_old(a0, a1, a2, a3, a4, a5);
	case NR_epoll_wait_old: return lx_epoll_wait_old(a0, a1, a2, a3, a4, a5);
	case NR_remap_file_pages: return lx_remap_file_pages(a0, a1, a2, a3, a4, a5);
	case NR_restart_syscall: return lx_restart_syscall(a0, a1, a2, a3, a4, a5);
	case NR_semtimedop: return lx_semtimedop(a0, a1, a2, a3, a4, a5);
	case NR_fadvise64: return lx_fadvise64(a0, a1, a2, a3, a4, a5);
	case NR_timer_create: return lx_timer_create(a0, a1, a2, a3, a4, a5);
	case NR_timer_settime: return lx_timer_settime(a0, a1, a2, a3, a4, a5);
	case NR_timer_gettime: return lx_timer_gettime(a0, a1, a2, a3, a4, a5);
	case NR_timer_getoverrun: return lx_timer_getoverrun(a0, a1, a2, a3, a4, a5);
	case NR_timer_delete: return lx_timer_delete(a0, a1, a2, a3, a4, a5);
	case NR_clock_settime: return lx_clock_settime(a0, a1, a2, a3, a4, a5);
	case NR_clock_gettime: return lx_clock_gettime(a0, a1, a2, a3, a4, a5);
	case NR_clock_getres: return lx_clock_getres(a0, a1, a2, a3, a4, a5);
	case NR_clock_nanosleep: return lx_clock_nanosleep(a0, a1, a2, a3, a4, a5);
	case NR_epoll_wait: return lx_epoll_wait(a0, a1, a2, a3, a4, a5);
	case NR_epoll_ctl: return lx_epoll_ctl(a0, a1, a2, a3, a4, a5);
	case NR_tgkill: return lx_tgkill(a0, a1, a2, a3, a4, a5);
	case NR_utimes: return lx_utimes(a0, a1, a2, a3, a4, a5);
	case NR_vserver: return lx_vserver(a0, a1, a2, a3, a4, a5);
	case NR_mbind: return lx_mbind(a0, a1, a2, a3, a4, a5);
	case NR_set_mempolicy: return lx_set_mempolicy(a0, a1, a2, a3, a4, a5);
	case NR_get_mempolicy: return lx_get_mempolicy(a0, a1, a2, a3, a4, a5);
	case NR_mq_open: return lx_mq_open(a0, a1, a2, a3, a4, a5);
	case NR_mq_unlink: return lx_mq_unlink(a0, a1, a2, a3, a4, a5);
	case NR_mq_timedsend: return lx_mq_timedsend(a0, a1, a2, a3, a4, a5);
	case NR_mq_timedreceive: return lx_mq_timedreceive(a0, a1, a2, a3, a4, a5);
	case NR_mq_notify: return lx_mq_notify(a0, a1, a2, a3, a4, a5);
	case NR_mq_getsetattr: return lx_mq_getsetattr(a0, a1, a2, a3, a4, a5);
	case NR_kexec_load: return lx_kexec_load(a0, a1, a2, a3, a4, a5);
	case NR_waitid: return lx_waitid(a0, a1, a2, a3, a4, a5);
	case NR_add_key: return lx_add_key(a0, a1, a2, a3, a4, a5);
	case NR_request_key: return lx_request_key(a0, a1, a2, a3, a4, a5);
	case NR_keyctl: return lx_keyctl(a0, a1, a2, a3, a4, a5);
	case NR_ioprio_set: return lx_ioprio_set(a0, a1, a2, a3, a4, a5);
	case NR_ioprio_get: return lx_ioprio_get(a0, a1, a2, a3, a4, a5);
	case NR_inotify_init: return lx_inotify_init(a0, a1, a2, a3, a4, a5);
	case NR_inotify_add_watch: return lx_inotify_add_watch(a0, a1, a2, a3, a4, a5);
	case NR_inotify_rm_watch: return lx_inotify_rm_watch(a0, a1, a2, a3, a4, a5);
	case NR_migrate_pages: return lx_migrate_pages(a0, a1, a2, a3, a4, a5);
	case NR_mkdirat: return lx_mkdirat(a0, a1, a2, a3, a4, a5);
	case NR_mknodat: return lx_mknodat(a0, a1, a2, a3, a4, a5);
	case NR_fchownat: return lx_fchownat(a0, a1, a2, a3, a4, a5);
	case NR_futimesat: return lx_futimesat(a0, a1, a2, a3, a4, a5);
	case NR_unlinkat: return lx_unlinkat(a0, a1, a2, a3, a4, a5);
	case NR_renameat: return lx_renameat(a0, a1, a2, a3, a4, a5);
	case NR_linkat: return lx_linkat(a0, a1, a2, a3, a4, a5);
	case NR_symlinkat: return lx_symlinkat(a0, a1, a2, a3, a4, a5);
	case NR_readlinkat: return lx_readlinkat(a0, a1, a2, a3, a4, a5);
	case NR_fchmodat: return lx_fchmodat(a0, a1, a2, a3, a4, a5);
	case NR_pselect6: return lx_pselect6(a0, a1, a2, a3, a4, a5);
	case NR_ppoll: return lx_ppoll(a0, a1, a2, a3, a4, a5);
	case NR_unshare: return lx_unshare(a0, a1, a2, a3, a4, a5);
	case NR_set_robust_list: return lx_set_robust_list(a0, a1, a2, a3, a4, a5);
	case NR_get_robust_list: return lx_get_robust_list(a0, a1, a2, a3, a4, a5);
	case NR_splice: return lx_splice(a0, a1, a2, a3, a4, a5);
	case NR_tee: return lx_tee(a0, a1, a2, a3, a4, a5);
	case NR_sync_file_range: return lx_sync_file_range(a0, a1, a2, a3, a4, a5);
	case NR_vmsplice: return lx_vmsplice(a0, a1, a2, a3, a4, a5);
	case NR_move_pages: return lx_move_pages(a0, a1, a2, a3, a4, a5);
	case NR_utimensat: return lx_utimensat(a0, a1, a2, a3, a4, a5);
	case NR_epoll_pwait: return lx_epoll_pwait(a0, a1, a2, a3, a4, a5);
	case NR_signalfd: return lx_signalfd(a0, a1, a2, a3, a4, a5);
	case NR_timerfd_create: return lx_timerfd_create(a0, a1, a2, a3, a4, a5);
	case NR_eventfd: return lx_eventfd(a0, a1, a2, a3, a4, a5);
	case NR_timerfd_settime: return lx_timerfd_settime(a0, a1, a2, a3, a4, a5);
	case NR_timerfd_gettime: return lx_timerfd_gettime(a0, a1, a2, a3, a4, a5);
	case NR_accept4: return lx_accept4(a0, a1, a2, a3, a4, a5);
	case NR_signalfd4: return lx_signalfd4(a0, a1, a2, a3, a4, a5);
	case NR_eventfd2: return lx_eventfd2(a0, a1, a2, a3, a4, a5);
	case NR_epoll_create1: return lx_epoll_create1(a0, a1, a2, a3, a4, a5);
	case NR_dup3: return lx_dup3(a0, a1, a2, a3, a4, a5);
	case NR_pipe2: return lx_pipe2(a0, a1, a2, a3, a4, a5);
	case NR_inotify_init1: return lx_inotify_init1(a0, a1, a2, a3, a4, a5);
	case NR_preadv: return lx_preadv(a0, a1, a2, a3, a4, a5);
	case NR_pwritev: return lx_pwritev(a0, a1, a2, a3, a4, a5);
	case NR_rt_tgsigqueueinfo: return lx_rt_tgsigqueueinfo(a0, a1, a2, a3, a4, a5);
	case NR_perf_event_open: return lx_perf_event_open(a0, a1, a2, a3, a4, a5);
	case NR_recvmmsg: return lx_recvmmsg(a0, a1, a2, a3, a4, a5);
	case NR_fanotify_init: return lx_fanotify_init(a0, a1, a2, a3, a4, a5);
	case NR_fanotify_mark: return lx_fanotify_mark(a0, a1, a2, a3, a4, a5);
	case NR_name_to_handle_at: return lx_name_to_handle_at(a0, a1, a2, a3, a4, a5);
	case NR_open_by_handle_at: return lx_open_by_handle_at(a0, a1, a2, a3, a4, a5);
	case NR_clock_adjtime: return lx_clock_adjtime(a0, a1, a2, a3, a4, a5);
	case NR_syncfs: return lx_syncfs(a0, a1, a2, a3, a4, a5);
	case NR_sendmmsg: return lx_sendmmsg(a0, a1, a2, a3, a4, a5);
	case NR_setns: return lx_setns(a0, a1, a2, a3, a4, a5);
	case NR_getcpu: return lx_getcpu(a0, a1, a2, a3, a4, a5);
	case NR_process_vm_readv: return lx_process_vm_readv(a0, a1, a2, a3, a4, a5);
	case NR_process_vm_writev: return lx_process_vm_writev(a0, a1, a2, a3, a4, a5);
	case NR_kcmp: return lx_kcmp(a0, a1, a2, a3, a4, a5);
	case NR_finit_module: return lx_finit_module(a0, a1, a2, a3, a4, a5);
	case NR_sched_setattr: return lx_sched_setattr(a0, a1, a2, a3, a4, a5);
	case NR_sched_getattr: return lx_sched_getattr(a0, a1, a2, a3, a4, a5);
	case NR_renameat2: return lx_renameat2(a0, a1, a2, a3, a4, a5);
	case NR_seccomp: return lx_seccomp(a0, a1, a2, a3, a4, a5);
	case NR_memfd_create: return lx_memfd_create(a0, a1, a2, a3, a4, a5);
	case NR_kexec_file_load: return lx_kexec_file_load(a0, a1, a2, a3, a4, a5);
	case NR_bpf: return lx_bpf(a0, a1, a2, a3, a4, a5);
	case NR_execveat: return lx_execveat(a0, a1, a2, a3, a4, a5);
	case NR_userfaultfd: return lx_userfaultfd(a0, a1, a2, a3, a4, a5);
	case NR_membarrier: return lx_membarrier(a0, a1, a2, a3, a4, a5);
	case NR_mlock2: return lx_mlock2(a0, a1, a2, a3, a4, a5);
	case NR_copy_file_range: return lx_copy_file_range(a0, a1, a2, a3, a4, a5);
	case NR_preadv2: return lx_preadv2(a0, a1, a2, a3, a4, a5);
	case NR_pwritev2: return lx_pwritev2(a0, a1, a2, a3, a4, a5);
	case NR_pkey_mprotect: return lx_pkey_mprotect(a0, a1, a2, a3, a4, a5);
	case NR_pkey_alloc: return lx_pkey_alloc(a0, a1, a2, a3, a4, a5);
	case NR_pkey_free: return lx_pkey_free(a0, a1, a2, a3, a4, a5);
	case NR_statx: return lx_statx(a0, a1, a2, a3, a4, a5);
	case NR_io_pgetevents: return lx_io_pgetevents(a0, a1, a2, a3, a4, a5);
	case NR_rseq: return lx_rseq(a0, a1, a2, a3, a4, a5);
	case NR_uretprobe: return lx_uretprobe(a0, a1, a2, a3, a4, a5);
	case NR_uprobe: return lx_uprobe(a0, a1, a2, a3, a4, a5);
	case NR_pidfd_send_signal: return lx_pidfd_send_signal(a0, a1, a2, a3, a4, a5);
	case NR_io_uring_setup: return lx_io_uring_setup(a0, a1, a2, a3, a4, a5);
	case NR_io_uring_enter: return lx_io_uring_enter(a0, a1, a2, a3, a4, a5);
	case NR_io_uring_register: return lx_io_uring_register(a0, a1, a2, a3, a4, a5);
	case NR_open_tree: return lx_open_tree(a0, a1, a2, a3, a4, a5);
	case NR_move_mount: return lx_move_mount(a0, a1, a2, a3, a4, a5);
	case NR_fsopen: return lx_fsopen(a0, a1, a2, a3, a4, a5);
	case NR_fsconfig: return lx_fsconfig(a0, a1, a2, a3, a4, a5);
	case NR_fsmount: return lx_fsmount(a0, a1, a2, a3, a4, a5);
	case NR_fspick: return lx_fspick(a0, a1, a2, a3, a4, a5);
	case NR_pidfd_open: return lx_pidfd_open(a0, a1, a2, a3, a4, a5);
	case NR_clone3: return lx_clone3(a0, a1, a2, a3, a4, a5);
	case NR_close_range: return lx_close_range(a0, a1, a2, a3, a4, a5);
	case NR_openat2: return lx_openat2(a0, a1, a2, a3, a4, a5);
	case NR_pidfd_getfd: return lx_pidfd_getfd(a0, a1, a2, a3, a4, a5);
	case NR_faccessat2: return lx_faccessat2(a0, a1, a2, a3, a4, a5);
	case NR_process_madvise: return lx_process_madvise(a0, a1, a2, a3, a4, a5);
	case NR_epoll_pwait2: return lx_epoll_pwait2(a0, a1, a2, a3, a4, a5);
	case NR_mount_setattr: return lx_mount_setattr(a0, a1, a2, a3, a4, a5);
	case NR_quotactl_fd: return lx_quotactl_fd(a0, a1, a2, a3, a4, a5);
	case NR_landlock_create_ruleset: return lx_landlock_create_ruleset(a0, a1, a2, a3, a4, a5);
	case NR_landlock_add_rule: return lx_landlock_add_rule(a0, a1, a2, a3, a4, a5);
	case NR_landlock_restrict_self: return lx_landlock_restrict_self(a0, a1, a2, a3, a4, a5);
	case NR_memfd_secret: return lx_memfd_secret(a0, a1, a2, a3, a4, a5);
	case NR_process_mrelease: return lx_process_mrelease(a0, a1, a2, a3, a4, a5);
	case NR_futex_waitv: return lx_futex_waitv(a0, a1, a2, a3, a4, a5);
	case NR_set_mempolicy_home_node: return lx_set_mempolicy_home_node(a0, a1, a2, a3, a4, a5);
	case NR_cachestat: return lx_cachestat(a0, a1, a2, a3, a4, a5);
	case NR_fchmodat2: return lx_fchmodat2(a0, a1, a2, a3, a4, a5);
	case NR_map_shadow_stack: return lx_map_shadow_stack(a0, a1, a2, a3, a4, a5);
	case NR_futex_wake: return lx_futex_wake(a0, a1, a2, a3, a4, a5);
	case NR_futex_wait: return lx_futex_wait(a0, a1, a2, a3, a4, a5);
	case NR_futex_requeue: return lx_futex_requeue(a0, a1, a2, a3, a4, a5);
	case NR_statmount: return lx_statmount(a0, a1, a2, a3, a4, a5);
	case NR_listmount: return lx_listmount(a0, a1, a2, a3, a4, a5);
	case NR_lsm_get_self_attr: return lx_lsm_get_self_attr(a0, a1, a2, a3, a4, a5);
	case NR_lsm_set_self_attr: return lx_lsm_set_self_attr(a0, a1, a2, a3, a4, a5);
	case NR_lsm_list_modules: return lx_lsm_list_modules(a0, a1, a2, a3, a4, a5);
	case NR_mseal: return lx_mseal(a0, a1, a2, a3, a4, a5);
	case NR_setxattrat: return lx_setxattrat(a0, a1, a2, a3, a4, a5);
	case NR_getxattrat: return lx_getxattrat(a0, a1, a2, a3, a4, a5);
	case NR_listxattrat: return lx_listxattrat(a0, a1, a2, a3, a4, a5);
	case NR_removexattrat: return lx_removexattrat(a0, a1, a2, a3, a4, a5);
	case NR_open_tree_attr: return lx_open_tree_attr(a0, a1, a2, a3, a4, a5);
	case NR_file_getattr: return lx_file_getattr(a0, a1, a2, a3, a4, a5);
	case NR_file_setattr: return lx_file_setattr(a0, a1, a2, a3, a4, a5);
	case NR_listns: return lx_listns(a0, a1, a2, a3, a4, a5);
	case NR_rseq_slice_yield: return lx_rseq_slice_yield(a0, a1, a2, a3, a4, a5);
	case NR_fchroot: return lx_fchroot(a0, a1, a2, a3, a4, a5);
	default:
		lx_note_unimplemented(nr);
		return ULX_ENOSYS;
	}
}

/* A copy of one of the mode's blocks, one page long. */
static void *copy_page(const void *src)
{
	void *d = ulx_alloc_pages(1);

	if (d)
		memcpy(d, src, LX_PAGE);
	return d;
}

/* fork: the child gets copies of the blocks it inherits.  Those are the
 * credentials and limits (the pstate page) and the brk, mmap and descriptor
 * state (the mm block and its fd page).  The thread group is not inherited:
 * the kernel zeroed the child's state, so the child makes its own group.  A
 * block the parent has not made yet stays unmade in the child. */
static int linux_fork(const uint64_t *parent, uint64_t *child)
{
	const struct lx_mm *pm = (const void *)(uintptr_t)parent[ST_MM];
	struct lx_mm *cm = NULL;
	void *ps = NULL, *fds = NULL;

	if (parent[ST_PSTATE]) {
		ps = copy_page((const void *)(uintptr_t)parent[ST_PSTATE]);
		if (!ps)
			return -1;
	}
	if (pm) {
		cm = copy_page(pm);
		if (cm && pm->fds)
			fds = copy_page(pm->fds);
		if (!cm || (pm->fds && !fds))
			goto fail;
		cm->fds = fds;
	}
	if (ps)
		child[ST_PSTATE] = (uint64_t)(uintptr_t)ps;
	if (cm)
		child[ST_MM] = (uint64_t)(uintptr_t)cm;
	return 0;

fail:
	if (ps)
		ulx_free_pages(ps, 1);
	if (cm)
		ulx_free_pages(cm, 1);
	if (fds)
		ulx_free_pages(fds, 1);
	return -1;
}

static const struct ulx_compat linux_mode = {
	.name    = "linux",
	.load    = lx_load,
	.syscall = linux_syscall,
	.fork    = linux_fork,
};

static int linux_init(void)
{
	return ulx_compat_register(&linux_mode) == 0 ? 0 : -1;
}

ULX_MODULE(ULX_BOLT, "linux-compat", linux_init, NULL);
