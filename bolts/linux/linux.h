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
#include "nr.h"
#include "syscalls.h"

/* negated errno values, as Linux returns them in %rax */
#define LX_ENOENT   2
#define LX_EIO      5
#define LX_EBADF    9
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
#define LX_ERANGE  34

#define LX_PAGE    4096ULL
/* The volume a Linux program's files and libraries come from (see vfs.c). */
#define LX_VOLUME  "nvme2"
#define LX_AT_FDCWD (-100L)

/* State that every thread of one process shares.  The mode keeps a pointer
 * to it in word ST_MM of the process's compatibility state.  A thread copies
 * that pointer when it is created, so all threads reach the same block.
 * lx_mm() makes the block on first use; it is NULL only if no memory is left. */
#define ST_MM 0
#define ST_PSTATE 2                 /* the process's credentials and limits (sys_proc.c) */
struct lx_fdtab;                    /* vfs.c: the open-file table */
struct lx_mm {
	uint64_t brk;                   /* the program break */
	uint64_t mmap;                  /* next free address for anonymous maps */
	uint64_t init;                  /* nonzero once brk and mmap are set */
	struct lx_fdtab *fds;           /* open files; NULL until the first open */
};
struct lx_mm *lx_mm(void);          /* mode.c */

/* The calls, one function per Linux system call.  Arguments and results
 * are as the Linux ABI defines them. */

/* vfs.c: read and write route by descriptor kind */
long lx_read(long fd, long uaddr, long count);
long lx_write(long fd, long uaddr, long count);

/* files.c */
long lx_writev(long fd, long uiov, long iovcnt);
long lx_ioctl(long fd, long req, long arg);

/* vfs.c: files on the LaxFS volume (read-only) */
long lx_openat(long dirfd, long path, long flags, long mode);
long lx_close(long fd);
long lx_vfs_read(long fd, long uaddr, long count);
long lx_vfs_pread(long fd, long uaddr, long count, long pos);
long lx_lseek(long fd, long off, long whence);
long lx_getdents64(long fd, long uaddr, long count);
long lx_fstat(long fd, long uaddr);
long lx_newfstatat(long dirfd, long path, long uaddr, long flags);
long lx_faccessat(long dirfd, long path, long mode);
long lx_fcntl(long fd, long cmd, long arg);
long lx_flock(long fd, long op);
long lx_ftruncate(long fd, long len);
long lx_fallocate(long fd, long mode, long off, long len);
long lx_mkdir(long path, long mode);
long lx_unlink(long path);
long lx_readlink(long dirfd, long path, long buf, long size);
long lx_getcwd(long uaddr, long size);

/* memory.c */
long lx_brk(long req);
long lx_mmap(long addr, long len, long prot, long flags, long fd, long off);
long lx_munmap(long addr, long len);
long lx_mprotect(long addr, long len, long prot);
long lx_madvise(long addr, long len, long advice);

/* signal.c: accepted, never delivered */
long lx_rt_sigaction(long sig, long act, long oact, long sigsetsize);
long lx_rt_sigprocmask(long how, long set, long oset, long sigsetsize);

/* process.c */
long lx_arch_prctl(long code, long addr);
long lx_uname(long uaddr);
long lx_getrandom(long uaddr, long len, long flags);
long lx_prctl(long option);
long lx_prlimit64(long resource, long uold);

/* loader.c: the image and the start-up stack a Linux _start expects */
int lx_load(uint64_t cr3, const void *image, size_t len,
	    const struct ulx_exec_args *args, uint64_t *entry, uint64_t *sp);
/* loader.c: a whole file from the volume, in kernel pages (free with
 * ulx_free_pages; npages is the size rounded up to pages) */
int lx_read_file(const char *path, uint8_t **out, size_t *len);

/* mode.c: log a call the mode does not implement, once per number */
void lx_note_unimplemented(long nr);

/* ---- descriptors (vfs.c) ----
 *
 * A descriptor is an entry of the process's fd table, indexed by fd number.
 * The entry's kind says what it names.  A kind that has a kernel object keeps
 * a pointer to it in ref, and the owning file frees the object when no entry
 * names it any more: lx_fd_refs() counts the entries.  Threads share the
 * table, and no descriptor is ever passed to another process, so the table
 * is the only place a descriptor can be found. */
enum lx_kind {
	LXK_NONE = 0,
	LXK_FILE,                       /* volume file: ref is the inode */
	LXK_DIR,                        /* volume directory: ref is the inode, dslot its path */
	LXK_CONS_IN,                    /* standard input: end of file */
	LXK_CONS_OUT,                   /* standard output and error: the console */
	LXK_PIPE_R,                     /* struct lx_pipe * (pipe.c) */
	LXK_PIPE_W,
	LXK_EVENTFD,                    /* struct lx_evfd * (eventfd.c) */
	LXK_TIMERFD,                    /* struct lx_tfd * (eventfd.c) */
	LXK_EPOLL,                      /* struct lx_epoll * (epoll.c) */
	LXK_SOCKET,                     /* socket slot (sys_net.c) */
	LXK_MQ,                         /* message queue descriptor slot (sys_ipc.c) */
	LXK_INOTIFY,                    /* struct lx_notify * (notify.c) */
	LXK_FANOTIFY,                   /* struct lx_notify * (notify.c) */
	LXK_BATCH,                      /* struct lx_batch * (sys_uring.c) */
};

struct lx_file {
	uint64_t ref;                   /* see enum lx_kind */
	uint64_t off;                   /* file offset, or the readdir cookie */
	uint8_t  kind;
	uint8_t  cloexec;               /* FD_CLOEXEC */
	uint8_t  nonblock;              /* O_NONBLOCK: waits return -EAGAIN */
	uint8_t  dslot;                 /* directories: the slot of their path */
};

/* Poll bits, the same as Linux's POLLIN and friends and EPOLL* values. */
#define LX_POLLIN   0x001
#define LX_POLLOUT  0x004
#define LX_POLLERR  0x008
#define LX_POLLHUP  0x010
#define LX_POLLNVAL 0x020

struct lx_file *lx_fd_get(long fd);                  /* NULL if not open */
struct lx_file *lx_fd_get_kind(long fd, enum lx_kind kind);
long lx_fd_add(enum lx_kind kind, uint64_t ref, int cloexec);   /* lowest free fd */
int  lx_fd_refs(enum lx_kind kind, uint64_t ref);    /* entries naming it */
int  lx_fd_poll(const struct lx_file *f);            /* LX_POLL* bits now */

/* Waits.  A waiter sleeps on a key, and every change to an object wakes its
 * key and the event key, which epoll, poll and select wait on.  Callers
 * loop and recheck, because a wake can be spurious.  lx_wait returns 1 when
 * woken and 0 when the deadline passed (0: none). */
int  lx_wait(const void *key, uint64_t deadline);
int  lx_wait_events(uint64_t deadline);
void lx_wake(const void *key);
void lx_wake_events(void);

/* Each kind's object, implemented by the file that owns it. */
long lx_pipe_read(struct lx_file *f, long uaddr, long count);
long lx_pipe_write(struct lx_file *f, long uaddr, long count);
int  lx_pipe_poll(const struct lx_file *f);
void lx_pipe_free(uint64_t ref);
long lx_evfd_read(struct lx_file *f, long uaddr, long count);
long lx_evfd_write(struct lx_file *f, long uaddr, long count);
int  lx_evfd_poll(const struct lx_file *f);
void lx_evfd_free(uint64_t ref);
long lx_tfd_read(struct lx_file *f, long uaddr, long count);
int  lx_tfd_poll(const struct lx_file *f);
void lx_tfd_free(uint64_t ref);
int  lx_epoll_poll(const struct lx_file *f);
void lx_epoll_free(uint64_t ref);
int  lx_sock_poll(uint64_t slot);
void lx_sock_free(uint64_t slot);
int  lx_mq_poll(uint64_t slot);
void lx_mq_free(uint64_t slot);

/* A call that needs one of the kinds above is written with this macro. */
#define LX_SYS(name) \
	long lx_##name(long a0, long a1, long a2, long a3, long a4, long a5)

#ifndef LX_EPERM
#define LX_EPERM    1
#endif
#ifndef LX_EINTR
#define LX_EINTR    4
#endif
#ifndef LX_EAGAIN
#define LX_EAGAIN  11
#endif
#ifndef LX_EEXIST
#define LX_EEXIST  17
#endif
#ifndef LX_ENOSPC
#define LX_ENOSPC  28
#endif
#ifndef LX_ESPIPE
#define LX_ESPIPE  29
#endif
#ifndef LX_EPIPE
#define LX_EPIPE   32
#endif

#endif /* LINUX_BOLT_H */
