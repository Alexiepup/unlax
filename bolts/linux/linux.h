/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * linux.h - shared definitions of the Linux compatibility bolt.
 *
 * The bolt is several source files linked into one relocatable object
 * (see the Makefile): mode.c declares the mode and dispatches calls; the
 * other files each implement one group of Linux system calls.
 */
#ifndef LINUX_BOLT_H
#define LINUX_BOLT_H

#include <ulx/abi.h>
#include <ulx/module.h>
#include <ulx/elf.h>

/* negated errno values, as Linux returns them in %rax */
#define LX_ENOENT   2
#define LX_EIO      5
#define LX_EBADF    9
#define LX_EAGAIN  11
#define LX_ENOMEM  12
#define LX_EFAULT  14
#define LX_ENODEV  19
#define LX_ENOTDIR 20
#define LX_EISDIR  21
#define LX_EINVAL  22
#define LX_EMFILE  24
#define LX_ENOTTY  25
#define LX_EROFS   30
#define LX_ENAMETOOLONG 36
#define LX_ENOSYS  38
#define LX_ETIMEDOUT 110

#define LX_PAGE    4096ULL
#define LX_AT_FDCWD (-100L)

/* State that every thread of one process shares.  The mode keeps a pointer
 * to it in word ST_MM of the process's compatibility state.  A thread copies
 * that pointer when it is created, so all threads reach the same block.
 * lx_mm() makes the block on first use; it is NULL only if no memory is left. */
#define ST_MM 0
struct lx_fdtab;                    /* vfs.c: the open-file table */
struct lx_mm {
	uint64_t brk;                   /* the program break */
	uint64_t mmap;                  /* next free address for anonymous maps */
	uint64_t init;                  /* nonzero once brk and mmap are set */
	struct lx_fdtab *fds;           /* open files; NULL until the first open */
	int      tgid;                  /* the pid of the process's first thread */
};
struct lx_mm *lx_mm(void);          /* mode.c */

/* The calls, one function per Linux system call.  Arguments and results
 * are as the Linux ABI defines them. */

/* files.c: the standard streams go to the console; other fds are files */
long lx_read(long fd, long uaddr, long count);
long lx_write(long fd, long uaddr, long count);
long lx_writev(long fd, long uiov, long iovcnt);
long lx_ioctl(long fd, long req, long arg);

/* vfs.c: files on the LaxFS volume (read-only) */
long lx_openat(long dirfd, long path, long flags, long mode);
long lx_close(long fd);
long lx_vfs_read(long fd, long uaddr, long count);
long lx_lseek(long fd, long off, long whence);
long lx_getdents64(long fd, long uaddr, long count);
long lx_fstat(long fd, long uaddr);
long lx_newfstatat(long dirfd, long path, long uaddr, long flags);
long lx_faccessat(long dirfd, long path, long mode);

/* memory.c */
long lx_brk(long req);
long lx_mmap(long addr, long len, long prot, long flags, long fd, long off);
long lx_munmap(long addr, long len);
long lx_mprotect(long addr, long len, long prot);

/* signal.c: accepted, never delivered */
long lx_rt_sigaction(long sig, long act, long oact, long sigsetsize);
long lx_rt_sigprocmask(long how, long set, long oset, long sigsetsize);

/* process.c */
long lx_arch_prctl(long code, long addr);
long lx_uname(long uaddr);

/* thread.c: threads, futexes, sleeping, the clock */
long lx_clone(long flags, long stack, long ptid, long ctid, long tls);
long lx_clone3(long uargs, long size);
long lx_set_tid_address(long addr);
long lx_getpid(void);
long lx_futex(long uaddr, long op, long val, long timeout, long uaddr2, long val3);
long lx_sched_yield(void);
long lx_sched_getaffinity(long pid, long len, long uaddr);
long lx_set_robust_list(long head, long len);
long lx_clock_gettime(long clock, long uaddr);
long lx_nanosleep(long req, long rem);
long lx_exit(long status);
long lx_exit_group(long status);

/* loader.c: the image and the start-up stack a Linux _start expects */
int lx_load(uint64_t cr3, const void *image, size_t len,
	    uint64_t *entry, uint64_t *sp);

#endif /* LINUX_BOLT_H */
