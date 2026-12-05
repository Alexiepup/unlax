// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * sys_fs.c - the calls on paths and descriptors that vfs.c does not cover:
 * changes to the volume (all -EROFS), extended attributes, statx, openat2,
 * getdents, and the calls that need a subsystem the mode does not have.
 *
 * The volume is read-only, so a call that would change it fails with
 * -EROFS, after the name it names is looked up, as Linux does.  The volume
 * has no extended attributes, so every attribute read finds none.
 */
#include "linux.h"

#define U __attribute__((unused))
#define LX_CALL(fn) long fn(long a0 U, long a1 U, long a2 U, long a3 U, long a4 U, long a5 U)
#define REFUSE(fn, err) LX_CALL(fn) { return -(err); }

#ifndef LX_ENODATA
#define LX_ENODATA 61
#endif

#define PROT_RW       3
#define MAP_PRIVATE   0x02
#define MAP_ANONYMOUS 0x20
#define F_GETFD       1
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_EMPTY_PATH      0x1000
#define AT_EACCESS         0x200
#define STATX_BASIC_STATS  0x7ff
#define OPEN_HOW_BYTES     24
#define GETDENTS_MAX       LX_PAGE

/* struct stat on x86_64, as the stat calls write it */
struct stat_in {
	uint64_t dev, ino, nlink;
	uint32_t mode, uid, gid, pad0;
	uint64_t rdev, size, blksize, blocks;
	uint64_t atime, atime_nsec, mtime, mtime_nsec, ctime, ctime_nsec;
	int64_t  reserved[3];
};
_Static_assert(sizeof(struct stat_in) == 144, "struct stat is 144 bytes on x86_64");

/* struct statx, for statx(2) */
struct statx_ts {
	int64_t  sec;
	uint32_t nsec;
	int32_t  reserved;
};
struct statx_out {
	uint32_t mask, blksize;
	uint64_t attributes;
	uint32_t nlink, uid, gid;
	uint16_t mode, spare0;
	uint64_t ino, size, blocks, attributes_mask;
	struct statx_ts atime, btime, ctime, mtime;
	uint32_t rdev_major, rdev_minor, dev_major, dev_minor;
	uint64_t mnt_id;
	uint32_t dio_mem_align, dio_offset_align;
	uint64_t spare3[12];
};
_Static_assert(sizeof(struct statx_out) == 256, "struct statx is 256 bytes");

/* struct open_how, for openat2(2) */
struct open_how {
	uint64_t flags, mode, resolve;
};

/* struct linux_dirent64 as getdents64 writes it, and struct linux_dirent,
 * the older layout that getdents writes. */
static uint8_t dir_in[LX_PAGE];
static uint8_t dir_out[LX_PAGE];
static struct stat_in st_in;

static int fd_open(long fd)
{
	return lx_fcntl(fd, F_GETFD, 0) == 0;
}

/* A scratch page of user memory, for calls that go through user copies.
 * Returns 0 if none is left. */
static uint64_t scratch_map(void)
{
	long va = lx_mmap(0, (long)LX_PAGE, PROT_RW, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	return va < 0 ? 0 : (uint64_t)va;
}

/* Whether the object a path names exists: 0, or the errno of the lookup. */
static long path_check(long dirfd, long upath, long flags)
{
	uint64_t va = scratch_map();
	long rc;

	if (!va)
		return -LX_ENOMEM;
	rc = lx_newfstatat(dirfd, upath, (long)va, flags);
	lx_munmap((long)va, (long)LX_PAGE);
	return rc;
}

/* A change to the object a path names: its lookup errors come first. */
static long ro_path(long dirfd, long upath)
{
	long rc = path_check(dirfd, upath, 0);

	return rc < 0 ? rc : -LX_EROFS;
}

/* A change to a new name: nothing is looked up, so it is EROFS. */
static long ro_new(void)
{
	return -LX_EROFS;
}

/* A change through a descriptor.  The standard streams are not files. */
static long ro_fd(long fd)
{
	if (fd >= 0 && fd <= 2)
		return -LX_EINVAL;
	if (!fd_open(fd))
		return -LX_EBADF;
	return -LX_EROFS;
}

/* An attribute read through a descriptor: the descriptor must be open. */
static long fd_attr(long fd)
{
	if (!fd_open(fd))
		return -LX_EBADF;
	return 0;
}

LX_CALL(lx_rename)     { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_renameat)   { return ro_path(a0, a1); }
LX_CALL(lx_renameat2)  { return ro_path(a0, a1); }
LX_CALL(lx_rmdir)      { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_link)       { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_linkat)     { return ro_path(a0, a1); }
LX_CALL(lx_unlinkat)   { return ro_path(a0, a1); }
LX_CALL(lx_chmod)      { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_fchmodat)   { return ro_path(a0, a1); }
LX_CALL(lx_fchmodat2)  { return ro_path(a0, a1); }
LX_CALL(lx_fchmod)     { return ro_fd(a0); }
LX_CALL(lx_chown)      { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_lchown)     { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_fchownat)   { return ro_path(a0, a1); }
LX_CALL(lx_fchown)     { return ro_fd(a0); }
LX_CALL(lx_truncate)   { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_utime)      { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_utimes)     { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_futimesat)  { return ro_path(a0, a1); }

/* utimensat with no path is futimens on the descriptor. */
LX_CALL(lx_utimensat)
{
	return a1 ? ro_path(a0, a1) : ro_fd(a0);
}

/* Creating a name: the parent must exist, which the mode does not check
 * separately, so the answer is EROFS for every one. */
LX_CALL(lx_creat)      { return ro_new(); }
LX_CALL(lx_symlink)    { return ro_new(); }
LX_CALL(lx_symlinkat)  { return ro_new(); }
LX_CALL(lx_mknod)      { return ro_new(); }
LX_CALL(lx_mknodat)    { return ro_new(); }
LX_CALL(lx_mkdirat)    { return ro_new(); }

LX_CALL(lx_fsync)      { return ro_fd(a0); }
LX_CALL(lx_fdatasync)  { return ro_fd(a0); }
LX_CALL(lx_syncfs)     { return ro_fd(a0); }
LX_CALL(lx_sync_file_range) { return ro_fd(a0); }

/* sync has no descriptor, and nothing on the volume is ever dirty to flush. */
LX_CALL(lx_sync)       { return -LX_EROFS; }

/* Extended attributes.  Setting or removing one is a change to the volume. */
LX_CALL(lx_setxattr)     { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_lsetxattr)    { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_setxattrat)   { return ro_path(a0, a1); }
LX_CALL(lx_fsetxattr)    { return ro_fd(a0); }
LX_CALL(lx_removexattr)  { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_lremovexattr) { return ro_path(LX_AT_FDCWD, a0); }
LX_CALL(lx_removexattrat){ return ro_path(a0, a1); }
LX_CALL(lx_fremovexattr) { return ro_fd(a0); }
LX_CALL(lx_file_setattr) { return ro_path(a0, a1); }

/* Reads.  No file has an attribute, so the one asked for is absent (ENODATA)
 * and the list of names is empty.  The name must still exist. */
LX_CALL(lx_getxattr)     { long rc = path_check(LX_AT_FDCWD, a0, 0); return rc < 0 ? rc : -LX_ENODATA; }
LX_CALL(lx_lgetxattr)    { long rc = path_check(LX_AT_FDCWD, a0, 0); return rc < 0 ? rc : -LX_ENODATA; }
LX_CALL(lx_getxattrat)   { long rc = path_check(a0, a1, 0); return rc < 0 ? rc : -LX_ENODATA; }
LX_CALL(lx_fgetxattr)    { long rc = fd_attr(a0); return rc < 0 ? rc : -LX_ENODATA; }
LX_CALL(lx_listxattr)    { long rc = path_check(LX_AT_FDCWD, a0, 0); return rc < 0 ? rc : 0; }
LX_CALL(lx_llistxattr)   { long rc = path_check(LX_AT_FDCWD, a0, 0); return rc < 0 ? rc : 0; }
LX_CALL(lx_listxattrat)  { long rc = path_check(a0, a1, 0); return rc < 0 ? rc : 0; }
LX_CALL(lx_flistxattr)   { return fd_attr(a0); }

/* statx: the stat calls fill the stat form, which is converted here. */
static void stat_to_statx(const struct stat_in *s, struct statx_out *x)
{
	memset(x, 0, sizeof *x);
	x->mask = STATX_BASIC_STATS;
	x->blksize = (uint32_t)s->blksize;
	x->nlink = (uint32_t)s->nlink;
	x->uid = s->uid;
	x->gid = s->gid;
	x->mode = (uint16_t)s->mode;
	x->ino = s->ino;
	x->size = s->size;
	x->blocks = s->blocks;
	x->atime.sec = (int64_t)s->atime;
	x->atime.nsec = (uint32_t)s->atime_nsec;
	x->mtime.sec = (int64_t)s->mtime;
	x->mtime.nsec = (uint32_t)s->mtime_nsec;
	x->ctime.sec = (int64_t)s->ctime;
	x->ctime.nsec = (uint32_t)s->ctime_nsec;
	x->dev_minor = 1;            /* the volume's device number, as stat reports */
}

LX_CALL(lx_statx)
{
	struct statx_out x;
	uint64_t va = scratch_map();
	long rc;

	if (!va)
		return -LX_ENOMEM;
	rc = lx_newfstatat(a0, a1, (long)va, a2 & AT_EMPTY_PATH);
	if (rc == 0 && ulx_user_copy_in(&st_in, va, sizeof st_in) < 0)
		rc = -LX_EFAULT;
	lx_munmap((long)va, (long)LX_PAGE);
	if (rc < 0)
		return rc;
	stat_to_statx(&st_in, &x);
	if (ulx_user_copy_out((uint64_t)a4, &x, sizeof x) < 0)
		return -LX_EFAULT;
	return 0;
}

LX_CALL(lx_openat2)
{
	struct open_how how;

	if (a3 < OPEN_HOW_BYTES)
		return -LX_EINVAL;
	if (ulx_user_copy_in(&how, (uint64_t)a2, sizeof how) < 0)
		return -LX_EFAULT;
	if (how.resolve)
		return -LX_ENOSYS;   /* RESOLVE_* limits are not enforced */
	return lx_openat(a0, a1, (long)how.flags, (long)how.mode);
}

LX_CALL(lx_faccessat2)
{
	if (a3 & ~(long)(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH | AT_EACCESS))
		return -LX_EINVAL;
	return lx_faccessat(a0, a1, a2);
}

LX_CALL(lx_readlinkat)
{
	return lx_readlink(a0, a1, a2, a3);
}

/* getdents: the older layout, from getdents64.  The entries are read in a
 * request of three quarters of the count, so the converted entries, which
 * are at most four thirds of the bytes read, always fit in the count. */
static void dirent_convert(long bytes, long count, long *out_len)
{
	long off = 0, out = 0;

	while (off < bytes) {
		uint16_t reclen64, reclen;
		size_t nl = 0;

		memcpy(&reclen64, dir_in + off + 16, sizeof reclen64);
		while (nl + 19 < reclen64 && dir_in[off + 19 + nl])
			nl++;
		reclen = (uint16_t)ALIGN_UP(18 + nl + 2, 8);
		if (out + reclen > count)
			break;
		memcpy(dir_out + out, dir_in + off, 8);          /* d_ino */
		memcpy(dir_out + out + 8, dir_in + off + 8, 8);  /* d_off */
		memcpy(dir_out + out + 16, &reclen, sizeof reclen);
		memcpy(dir_out + out + 18, dir_in + off + 19, nl);
		memset(dir_out + out + 18 + nl, 0, reclen - (18 + nl));
		dir_out[out + reclen - 1] = dir_in[off + 18];    /* d_type */
		out += reclen;
		off += reclen64;
	}
	*out_len = out;
}

LX_CALL(lx_getdents)
{
	long request = a2 > (long)GETDENTS_MAX ? (long)GETDENTS_MAX : a2;
	uint64_t va;
	long bytes, out = 0;

	if (a2 <= 0)
		return -LX_EINVAL;
	request = request * 3 / 4;
	va = scratch_map();
	if (!va)
		return -LX_ENOMEM;
	bytes = lx_getdents64(a0, (long)va, request);
	if (bytes > 0 && ulx_user_copy_in(dir_in, va, (size_t)bytes) < 0)
		bytes = -LX_EFAULT;
	lx_munmap((long)va, (long)LX_PAGE);
	if (bytes <= 0)
		return bytes;
	dirent_convert(bytes, a2 > (long)GETDENTS_MAX ? (long)GETDENTS_MAX : a2, &out);
	if (out && ulx_user_copy_out((uint64_t)a1, dir_out, (size_t)out) < 0)
		return -LX_EFAULT;
	return out;
}

/* The current directory is not kept per process: there is no chdir. */
REFUSE(lx_chdir, LX_ENOSYS)
REFUSE(lx_fchdir, LX_ENOSYS)

/* The mode's mask is 022 and never changes, since no file is created.  The
 * old mask is returned. */
LX_CALL(lx_umask)      { return 022; }

/* Needs a subsystem the mode does not have: loaders, mounts, quotas, a
 * per-process root, STREAMS, file handles, the page cache, or volume
 * statistics. */
REFUSE(lx_uselib, LX_ENOSYS)
REFUSE(lx_ustat, LX_ENOSYS)
REFUSE(lx_statfs, LX_ENOSYS)
REFUSE(lx_fstatfs, LX_ENOSYS)
REFUSE(lx_sysfs, LX_ENOSYS)
REFUSE(lx_chroot, LX_ENOSYS)
REFUSE(lx_fchroot, LX_ENOSYS)
REFUSE(lx_pivot_root, LX_ENOSYS)
REFUSE(lx_quotactl, LX_ENOSYS)
REFUSE(lx_quotactl_fd, LX_ENOSYS)
REFUSE(lx_getpmsg, LX_ENOSYS)
REFUSE(lx_putpmsg, LX_ENOSYS)
REFUSE(lx_lookup_dcookie, LX_ENOSYS)
REFUSE(lx_name_to_handle_at, LX_ENOSYS)
REFUSE(lx_open_by_handle_at, LX_ENOSYS)
REFUSE(lx_file_getattr, LX_ENOSYS)
REFUSE(lx_cachestat, LX_ENOSYS)

/* The mount API and mount, umount, swap: no mount table is kept. */
REFUSE(lx_mount, LX_ENOSYS)
REFUSE(lx_umount2, LX_ENOSYS)
REFUSE(lx_swapon, LX_ENOSYS)
REFUSE(lx_swapoff, LX_ENOSYS)
REFUSE(lx_open_tree, LX_ENOSYS)
REFUSE(lx_move_mount, LX_ENOSYS)
REFUSE(lx_fsopen, LX_ENOSYS)
REFUSE(lx_fsconfig, LX_ENOSYS)
REFUSE(lx_fsmount, LX_ENOSYS)
REFUSE(lx_fspick, LX_ENOSYS)
REFUSE(lx_open_tree_attr, LX_ENOSYS)
REFUSE(lx_mount_setattr, LX_ENOSYS)
REFUSE(lx_statmount, LX_ENOSYS)
REFUSE(lx_listmount, LX_ENOSYS)

/* Event delivery for inotify and fanotify is not implemented. */
REFUSE(lx_inotify_init, LX_ENOSYS)
REFUSE(lx_inotify_init1, LX_ENOSYS)
REFUSE(lx_inotify_add_watch, LX_ENOSYS)
REFUSE(lx_inotify_rm_watch, LX_ENOSYS)
REFUSE(lx_fanotify_init, LX_ENOSYS)
REFUSE(lx_fanotify_mark, LX_ENOSYS)

/* io_uring is not implemented. */
REFUSE(lx_io_uring_setup, LX_ENOSYS)
REFUSE(lx_io_uring_enter, LX_ENOSYS)
REFUSE(lx_io_uring_register, LX_ENOSYS)
