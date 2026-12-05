// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * vfs.c - files on the LaxFS volume.
 *
 * The root volume is the block device LX_VOLUME, read-only.  Paths are
 * resolved from its root, since a process has no current directory, so a
 * relative path is taken from the root too.  Only AT_FDCWD is accepted as a
 * directory descriptor.
 *
 * A process's open files are a table of FD_MAX entries in one kernel page,
 * kept in the shared block of the process (lx_mm), so every thread sees the
 * same descriptors.  The page is taken on the first open and is not freed at
 * exit, because a mode has no exit hook yet (see the README).
 */
#include "linux.h"

#define FD_FIRST      3            /* 0, 1 and 2 are the standard streams */
#define FD_MAX        128
#define PATH_BYTES    4096
#define DIR_SLOTS     8            /* open directories with a known path */
#define DIR_PATH      128          /* longest path of one of them */
#define O_ACCMODE     03
#define O_CREAT       0100
#define O_DIRECTORY   0200000
#define W_OK          2
#define S_IFMT        0170000
#define S_IFDIR       0040000
#define AT_EMPTY_PATH 0x1000
#define LX_SEEK_SET 0
#define LX_SEEK_CUR 1
#define LX_SEEK_END 2

struct lx_file {
	uint64_t ino;
	uint64_t off;                   /* byte offset, or the readdir cookie */
	uint8_t  used;
	uint8_t  is_dir;
	uint8_t  dslot;                 /* directories: the slot of their path */
};

/* One page: the descriptors, then the paths of open directories.  A
 * descriptor relative to a directory (openat, fstatat) is resolved against
 * that path. */
struct lx_fdtab {
	struct lx_file f[FD_MAX];
	char dirs[DIR_SLOTS][DIR_PATH];  /* "" when the slot is free */
};
_Static_assert(sizeof(struct lx_fdtab) <= LX_PAGE, "the fd table must fit a page");

/* struct stat on x86_64 */
struct lx_stat {
	uint64_t st_dev, st_ino, st_nlink;
	uint32_t st_mode, st_uid, st_gid, pad0;
	uint64_t st_rdev, st_size, st_blksize, st_blocks;
	uint64_t st_atime, st_atime_nsec, st_mtime, st_mtime_nsec;
	uint64_t st_ctime, st_ctime_nsec;
	int64_t  reserved[3];
};
_Static_assert(sizeof(struct lx_stat) == 144, "struct stat is 144 bytes on x86_64");

/* The kernel runs one thing at a time, so one path buffer serves every call. */
static char path_buf[PATH_BYTES + 1];

/* Bytes moved between the volume and a process.  The kernel runs one call
 * at a time, so one buffer serves them all. */
static uint8_t io_chunk[16384];
static struct ulx_volume *volume;

static struct ulx_volume *get_volume(void)
{
	if (!volume && ulx_volume_mount(LX_VOLUME, &volume) != 0)
		return NULL;
	return volume;
}

/* Map a LaxFS module-API error to a Linux errno. */
static long lx_errno(int rc)
{
	switch (rc) {
	case ULX_ENOENT: return -LX_ENOENT;
	case ULX_EINVAL: return -LX_EINVAL;
	case ULX_ENOMEM: return -LX_ENOMEM;
	default:         return -LX_EIO;
	}
}

static struct lx_fdtab *fdtab(int create)
{
	struct lx_mm *m = lx_mm();

	if (!m)
		return NULL;
	if (!m->fds) {
		if (!create)
			return NULL;
		m->fds = ulx_alloc_pages(1);
	}
	return m->fds;
}

static struct lx_file *file_of(long fd)
{
	struct lx_fdtab *t;

	if (fd < FD_FIRST || fd - FD_FIRST >= FD_MAX)
		return NULL;
	t = fdtab(0);
	if (!t || !t->f[fd - FD_FIRST].used)
		return NULL;
	return &t->f[fd - FD_FIRST];
}

/* Copy a NUL-terminated string of at most max bytes from user memory.
 * Returns its length, or a negative errno. */
static long copy_path(long uaddr, char *buf, size_t max)
{
	for (size_t i = 0; i < max; i++) {
		if (ulx_user_copy_in(&buf[i], (uint64_t)uaddr + i, 1) < 0)
			return -LX_EFAULT;
		if (buf[i] == '\0')
			return (long)i;
	}
	return -LX_ENAMETOOLONG;
}

/* The absolute path of the last name resolve() looked up. */
static char resolved[PATH_BYTES + 1];

/* The path of an open directory, or NULL if fd is not one. */
static const char *dir_path_of(long fd)
{
	struct lx_file *f = file_of(fd);
	struct lx_fdtab *t;

	if (!f || !f->is_dir)
		return NULL;
	t = fdtab(0);
	return t ? t->dirs[f->dslot] : NULL;
}

/* Resolve the path an *at call names into resolved[]: an absolute path as
 * it is, a relative one against the root for AT_FDCWD, or a relative one
 * against an open directory. */
static long full_path(long dirfd, long upath)
{
	char name[PATH_BYTES];
	const char *base = "/";
	size_t bl, nl;
	long len;

	dirfd = (long)(int)dirfd;          /* a C int: the upper half is not set */
	len = copy_path(upath, name, sizeof(name) - 1);
	if (len < 0)
		return len;
	if (len == 0)
		return -LX_ENOENT;
	if (name[0] == '/') {
		if ((size_t)len + 1 > sizeof(resolved))
			return -LX_ENAMETOOLONG;
		memcpy(resolved, name, (size_t)len + 1);
		return 0;
	}
	if (dirfd != LX_AT_FDCWD) {
		base = dir_path_of(dirfd);
		if (!base)
			return file_of(dirfd) ? -LX_ENOTDIR : -LX_EBADF;
	}
	bl = strlen(base);
	nl = (size_t)len;
	if (bl + 1 + nl + 1 > sizeof(resolved))
		return -LX_ENAMETOOLONG;
	memcpy(resolved, base, bl);
	if (bl == 0 || resolved[bl - 1] != '/')
		resolved[bl++] = '/';
	memcpy(resolved + bl, name, nl + 1);
	return 0;
}

/* Resolve the path an *at call names to an inode of the volume. */
static long resolve(long dirfd, long upath, uint64_t *ino)
{
	struct ulx_volume *v;
	long rc;

	rc = full_path(dirfd, upath);
	if (rc)
		return rc;
	v = get_volume();
	if (!v)
		return -LX_ENODEV;
	rc = ulx_volume_resolve(v, resolved, ino);
	return rc ? lx_errno(rc) : 0;
}

static long fill_stat(uint64_t ino, long uaddr)
{
	struct ulx_volume *v = get_volume();
	struct lx_stat st;
	uint64_t size;
	uint32_t mode;
	int rc;

	if (!v)
		return -LX_ENODEV;
	rc = ulx_volume_stat(v, ino, &size, &mode);
	if (rc)
		return lx_errno(rc);
	memset(&st, 0, sizeof(st));
	st.st_dev = 1;
	st.st_ino = ino;
	st.st_nlink = 1;
	st.st_mode = mode;
	st.st_size = size;
	st.st_blksize = LX_PAGE;
	st.st_blocks = (size + 511) / 512;
	if (ulx_user_copy_out((uint64_t)uaddr, &st, sizeof(st)) < 0)
		return -LX_EFAULT;
	return 0;
}

long lx_openat(long dirfd, long upath, long flags, long mode)
{
	struct ulx_volume *v;
	struct lx_fdtab *t;
	struct lx_file *f;
	uint64_t ino, size;
	uint32_t m;
	long rc;
	int is_dir, i, slot;

	(void)mode;
	if ((flags & O_ACCMODE) != 0 || (flags & O_CREAT))
		return -LX_EROFS;
	rc = resolve(dirfd, upath, &ino);
	if (rc)
		return rc;
	v = get_volume();
	rc = ulx_volume_stat(v, ino, &size, &m);
	if (rc)
		return lx_errno(rc);
	is_dir = (m & S_IFMT) == S_IFDIR;
	if ((flags & O_DIRECTORY) && !is_dir)
		return -LX_ENOTDIR;

	t = fdtab(1);
	if (!t)
		return -LX_ENOMEM;
	slot = 0;
	if (is_dir) {
		/* keep the path, so names opened relative to this fd resolve */
		while (slot < DIR_SLOTS && t->dirs[slot][0])
			slot++;
		if (slot == DIR_SLOTS)
			return -LX_EMFILE;
		if (strlen(resolved) >= DIR_PATH)
			return -LX_ENAMETOOLONG;
		memcpy(t->dirs[slot], resolved, strlen(resolved) + 1);
	}
	for (i = 0; i < FD_MAX && t->f[i].used; i++)
		;
	if (i == FD_MAX) {
		if (is_dir)
			t->dirs[slot][0] = '\0';
		return -LX_EMFILE;
	}
	f = &t->f[i];
	f->ino = ino;
	f->off = 0;
	f->is_dir = (uint8_t)is_dir;
	f->dslot = (uint8_t)slot;
	f->used = 1;
	return i + FD_FIRST;
}

long lx_close(long fd)
{
	struct lx_file *f;

	if (fd >= 0 && fd < FD_FIRST)
		return 0;
	f = file_of(fd);
	if (!f)
		return -LX_EBADF;
	if (f->is_dir)
		fdtab(0)->dirs[f->dslot][0] = '\0';
	f->used = 0;
	return 0;
}

/* Copy up to count bytes of an open file, from *off, into the calling
 * process at uaddr, advancing *off.  Returns the bytes copied, or an error
 * if none were. */
static long copy_out_of(struct lx_file *f, uint64_t *off, uint64_t uaddr, long count)
{
	struct ulx_volume *v;
	long done = 0;

	if (f->is_dir)
		return -LX_EISDIR;
	if (count < 0)
		return -LX_EINVAL;
	v = get_volume();
	if (!v)
		return -LX_ENODEV;
	while (done < count) {
		size_t want = (size_t)(count - done) < sizeof(io_chunk)
			      ? (size_t)(count - done) : sizeof(io_chunk);
		size_t got = 0;
		int rc = ulx_volume_read(v, f->ino, *off, io_chunk, want, &got);

		if (rc)
			return done ? done : lx_errno(rc);
		if (got == 0)
			break;                 /* end of file */
		if (ulx_user_copy_out(uaddr + (uint64_t)done, io_chunk, got) < 0)
			return done ? done : -LX_EFAULT;
		*off += got;
		done += (long)got;
	}
	return done;
}

long lx_vfs_read(long fd, long uaddr, long count)
{
	struct lx_file *f = file_of(fd);

	if (!f)
		return -LX_EBADF;
	return copy_out_of(f, &f->off, (uint64_t)uaddr, count);
}

/* pread64: as read, at pos, and the file's own offset does not move */
long lx_vfs_pread(long fd, long uaddr, long count, long pos)
{
	struct lx_file *f = file_of(fd);
	uint64_t off;

	if (!f)
		return -LX_EBADF;
	if (pos < 0)
		return -LX_EINVAL;
	off = (uint64_t)pos;
	return copy_out_of(f, &off, (uint64_t)uaddr, count);
}

long lx_lseek(long fd, long off, long whence)
{
	struct lx_file *f = file_of(fd);
	int64_t base, n;
	uint64_t size;
	uint32_t mode;
	int rc;

	if (!f)
		return -LX_EBADF;
	if (f->is_dir) {
		/* A directory offset is a readdir cookie: only rewinding is defined. */
		if (whence == LX_SEEK_SET && off == 0) {
			f->off = 0;
			return 0;
		}
		return -LX_EINVAL;
	}
	switch (whence) {
	case LX_SEEK_SET:
		base = 0;
		break;
	case LX_SEEK_CUR:
		base = (int64_t)f->off;
		break;
	case LX_SEEK_END:
		rc = ulx_volume_stat(get_volume(), f->ino, &size, &mode);
		if (rc)
			return lx_errno(rc);
		base = (int64_t)size;
		break;
	default:
		return -LX_EINVAL;
	}
	n = base + off;
	if (n < 0)
		return -LX_EINVAL;
	f->off = (uint64_t)n;
	return n;
}

/* struct linux_dirent64: d_ino, d_off, d_reclen, d_type, d_name[] */
long lx_getdents64(long fd, long uaddr, long count)
{
	struct lx_file *f = file_of(fd);
	struct ulx_volume *v;
	uint8_t rec[288];
	long done = 0;

	if (!f)
		return -LX_EBADF;
	if (!f->is_dir)
		return -LX_ENOTDIR;
	if (count < 0)
		return -LX_EINVAL;
	v = get_volume();
	if (!v)
		return -LX_ENODEV;
	for (;;) {
		char name[256];
		size_t nl, reclen;
		uint64_t ino, cookie = f->off;
		uint8_t type;
		int rc = ulx_volume_readdir(v, f->ino, &cookie, name, &nl, &ino, &type);

		if (rc == ULX_ENOENT)
			break;
		if (rc)
			return done ? done : lx_errno(rc);
		reclen = (19 + nl + 1 + 7) & ~(size_t)7;
		if ((size_t)done + reclen > (size_t)count) {
			if (done == 0)
				return -LX_EINVAL;   /* the buffer cannot hold one entry */
			break;                       /* the rest comes on the next call */
		}
		memset(rec, 0, reclen);
		for (int i = 0; i < 8; i++) {
			rec[i] = (uint8_t)(ino >> (8 * i));
			rec[8 + i] = (uint8_t)(cookie >> (8 * i));
		}
		rec[16] = (uint8_t)reclen;
		rec[17] = (uint8_t)(reclen >> 8);
		rec[18] = type;
		memcpy(rec + 19, name, nl + 1);
		if (ulx_user_copy_out((uint64_t)uaddr + (uint64_t)done, rec, reclen) < 0)
			return done ? done : -LX_EFAULT;
		f->off = cookie;
		done += (long)reclen;
	}
	return done;
}

long lx_fstat(long fd, long uaddr)
{
	struct lx_file *f = file_of(fd);

	if (!f)
		return -LX_EBADF;
	return fill_stat(f->ino, uaddr);
}

long lx_newfstatat(long dirfd, long upath, long uaddr, long flags)
{
	uint64_t ino;
	uint8_t first;
	long rc;

	if ((flags & AT_EMPTY_PATH) &&
	    ulx_user_copy_in(&first, (uint64_t)upath, 1) == 0 && first == '\0')
		return lx_fstat(dirfd, uaddr);
	rc = resolve(dirfd, upath, &ino);
	if (rc)
		return rc;
	return fill_stat(ino, uaddr);
}

long lx_faccessat(long dirfd, long upath, long mode)
{
	uint64_t ino;
	long rc = resolve(dirfd, upath, &ino);

	if (rc)
		return rc;
	return (mode & W_OK) ? -LX_EROFS : 0;
}

/* The descriptor calls.  Nothing is ever executed, so close-on-exec has no
 * effect; reads never block, so O_NONBLOCK is accepted and has no effect.
 * Every file is read-only, so a call that would change one is refused. */
#define LX_F_GETFD 1
#define LX_F_SETFD 2
#define LX_F_GETFL 3
#define LX_F_SETFL 4

static int fd_is_open(long fd)
{
	if (fd >= 0 && fd < FD_FIRST)
		return 1;                      /* the standard streams */
	return file_of(fd) != NULL;
}

long lx_fcntl(long fd, long cmd, long arg)
{
	(void)arg;
	if (!fd_is_open(fd))
		return -LX_EBADF;
	switch (cmd) {
	case LX_F_GETFD:
	case LX_F_SETFD:
	case LX_F_GETFL:                   /* every open file is O_RDONLY */
	case LX_F_SETFL:
		return 0;
	default:
		return -LX_EINVAL;
	}
}

/* Advisory locks are not tracked: the volume is read-only, so there is no
 * write to exclude.  The call succeeds for an open descriptor. */
long lx_flock(long fd, long op)
{
	(void)op;
	return fd_is_open(fd) ? 0 : -LX_EBADF;
}

long lx_ftruncate(long fd, long len)
{
	(void)len;
	if (!fd_is_open(fd))
		return -LX_EBADF;
	return -LX_EINVAL;                 /* not open for writing */
}

long lx_fallocate(long fd, long mode, long off, long len)
{
	(void)mode; (void)off; (void)len;
	if (!fd_is_open(fd))
		return -LX_EBADF;
	return -LX_EBADF;                  /* not open for writing */
}

/* Creating and removing names is refused: the volume is read-only. */
long lx_mkdir(long upath, long mode)
{
	(void)upath; (void)mode;
	return -LX_EROFS;
}

long lx_unlink(long upath)
{
	(void)upath;
	return -LX_EROFS;
}

/* The volume has no symbolic links: a path that exists is not a link. */
long lx_readlink(long dirfd, long upath, long buf, long size)
{
	uint64_t ino;
	long rc;

	(void)buf; (void)size;
	rc = resolve(dirfd, upath, &ino);
	if (rc < 0)
		return rc;
	return -LX_EINVAL;
}

/* The working directory is always the volume root: chdir is not provided. */
long lx_getcwd(long uaddr, long size)
{
	static const char root[] = "/";

	if (size < (long)sizeof(root))
		return -LX_ERANGE;
	if (ulx_user_copy_out((uint64_t)uaddr, root, sizeof(root)) < 0)
		return -LX_EFAULT;
	return (long)sizeof(root);
}
