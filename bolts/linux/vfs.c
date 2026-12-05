// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * vfs.c - the descriptor table, and the files on the LaxFS volume.
 *
 * A process's descriptors are one table of FD_MAX entries in one kernel page,
 * kept in the shared block of the process (lx_mm), so every thread sees the
 * same descriptors.  Each entry has a kind (see linux.h): a volume file or
 * directory, the console, or an object another file owns (pipes, eventfd,
 * timerfd, epoll, sockets, queues).  This file routes each call by kind.
 *
 * The volume is LX_VOLUME, read-only.  Paths are resolved from its root, since
 * a process has no current directory, so a relative path is taken from the root
 * too.  Only AT_FDCWD is accepted as a directory descriptor.
 *
 * The table page is taken on the first use and is not freed at exit, because
 * a mode has no exit hook yet (see the README).
 */
#include "linux.h"

#define FD_MAX        128          /* fd numbers are indices of the table */
#define PATH_BYTES    4096
#define DIR_SLOTS     8            /* open directories with a known path */
#define DIR_PATH      128          /* longest path of one of them */
#define O_ACCMODE     03
#define O_CREAT       0100
#define O_NONBLOCK    04000
#define O_CLOEXEC     02000000
#define O_DIRECTORY   0200000
#define W_OK          2
#define S_IFMT        0170000
#define S_IFDIR       0040000
#define S_IFCHR       0020000
#define S_IFIFO       0010000
#define S_IFREG       0100000
#define S_IFSOCK      0140000
#define AT_EMPTY_PATH 0x1000
#define LX_SEEK_SET 0
#define LX_SEEK_CUR 1
#define LX_SEEK_END 2
#define LX_F_DUPFD         0
#define LX_F_GETFD         1
#define LX_F_SETFD         2
#define LX_F_GETFL         3
#define LX_F_SETFL         4
#define LX_F_DUPFD_CLOEXEC 1030
#define FD_CLOEXEC         1
#define WAKE_ALL           0x7fffffff

/* One page: the entries, then the paths of open directories.  A descriptor
 * relative to a directory (openat, fstatat) is resolved against that path. */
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

/* The absolute path of the last name resolve() looked up. */
static char resolved[PATH_BYTES + 1];

/* Bytes moved between the volume and a process.  The kernel runs one call
 * at a time, so one buffer serves them all. */
static uint8_t io_chunk[16384];
static struct ulx_volume *volume;

/* Every event wait sleeps on this key too (see lx_wait_events). */
static uint8_t event_anchor;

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

/* ---- the table ---- */

/* The table, made on first use with the standard streams in it.  Without
 * create it is NULL until the first descriptor. */
static struct lx_fdtab *fdtab(int create)
{
	struct lx_mm *m = lx_mm();

	if (!m)
		return NULL;
	if (!m->fds && create) {
		struct lx_fdtab *t = ulx_alloc_pages(1);

		if (t) {
			t->f[0].kind = LXK_CONS_IN;
			t->f[1].kind = LXK_CONS_OUT;
			t->f[2].kind = LXK_CONS_OUT;
		}
		m->fds = t;
	}
	return m->fds;
}

struct lx_file *lx_fd_get(long fd)
{
	struct lx_fdtab *t;

	if (fd < 0 || fd >= FD_MAX)
		return NULL;
	t = fdtab(fd <= 2);             /* the standard streams always exist */
	if (!t || t->f[fd].kind == LXK_NONE)
		return NULL;
	return &t->f[fd];
}

struct lx_file *lx_fd_get_kind(long fd, enum lx_kind kind)
{
	struct lx_file *f = lx_fd_get(fd);

	return f && f->kind == kind ? f : NULL;
}

static void entry_set(struct lx_file *f, enum lx_kind kind, uint64_t ref, int cloexec)
{
	f->kind = (uint8_t)kind;
	f->ref = ref;
	f->off = 0;
	f->cloexec = (uint8_t)cloexec;
	f->nonblock = 0;
	f->dslot = 0;
}

long lx_fd_add(enum lx_kind kind, uint64_t ref, int cloexec)
{
	struct lx_fdtab *t = fdtab(1);

	if (!t)
		return -LX_ENOMEM;
	for (long fd = 0; fd < FD_MAX; fd++) {
		if (t->f[fd].kind == LXK_NONE) {
			entry_set(&t->f[fd], kind, ref, cloexec);
			return fd;
		}
	}
	return -LX_EMFILE;
}

int lx_fd_refs(enum lx_kind kind, uint64_t ref)
{
	struct lx_fdtab *t = fdtab(0);
	int n = 0;

	for (long fd = 0; t && fd < FD_MAX; fd++) {
		if (t->f[fd].kind == kind && t->f[fd].ref == ref)
			n++;
	}
	return n;
}

/* Both ends of a pipe name one object. */
static int obj_refs(enum lx_kind kind, uint64_t ref)
{
	if (kind == LXK_PIPE_R || kind == LXK_PIPE_W)
		return lx_fd_refs(LXK_PIPE_R, ref) + lx_fd_refs(LXK_PIPE_W, ref);
	return lx_fd_refs(kind, ref);
}

static int dir_refs(uint8_t dslot)
{
	struct lx_fdtab *t = fdtab(0);
	int n = 0;

	for (long fd = 0; t && fd < FD_MAX; fd++) {
		if (t->f[fd].kind == LXK_DIR && t->f[fd].dslot == dslot)
			n++;
	}
	return n;
}

/* Close one entry.  Waiters on the object wake, and the object is freed
 * when no entry names it any more. */
static void entry_close(struct lx_file *f)
{
	enum lx_kind kind = f->kind;
	uint64_t ref = f->ref;
	uint8_t dslot = f->dslot;

	f->kind = LXK_NONE;
	if (kind == LXK_DIR) {
		if (!dir_refs(dslot))
			memset(fdtab(0)->dirs[dslot], 0, DIR_PATH);
		return;
	}
	if (kind == LXK_FILE || kind == LXK_CONS_IN || kind == LXK_CONS_OUT)
		return;
	lx_wake((const void *)(uintptr_t)ref);
	if (obj_refs(kind, ref))
		return;
	switch (kind) {
	case LXK_PIPE_R:
	case LXK_PIPE_W:  lx_pipe_free(ref); break;
	case LXK_EVENTFD: lx_evfd_free(ref); break;
	case LXK_TIMERFD: lx_tfd_free(ref); break;
	case LXK_EPOLL:   lx_epoll_free(ref); break;
	case LXK_SOCKET:  lx_sock_free(ref); break;
	case LXK_MQ:      lx_mq_free(ref); break;
	default:          break;
	}
}

/* The file kinds, which a read, lseek or stat of a volume file reaches. */
static struct lx_file *file_of(long fd)
{
	struct lx_file *f = lx_fd_get(fd);

	return f && (f->kind == LXK_FILE || f->kind == LXK_DIR) ? f : NULL;
}

/* The path of an open directory, or NULL if fd is not one. */
static const char *dir_path_of(long fd)
{
	struct lx_file *f = lx_fd_get_kind(fd, LXK_DIR);
	struct lx_fdtab *t;

	if (!f)
		return NULL;
	t = fdtab(0);
	return t ? t->dirs[f->dslot] : NULL;
}

static int fd_is_open(long fd)
{
	return lx_fd_get(fd) != NULL;
}

/* ---- polling and waiting ---- */

int lx_fd_poll(const struct lx_file *f)
{
	switch (f->kind) {
	case LXK_FILE:
	case LXK_DIR:
	case LXK_CONS_IN:   return LX_POLLIN;
	case LXK_CONS_OUT:  return LX_POLLOUT;
	case LXK_PIPE_R:
	case LXK_PIPE_W:    return lx_pipe_poll(f);
	case LXK_EVENTFD:   return lx_evfd_poll(f);
	case LXK_TIMERFD:   return lx_tfd_poll(f);
	case LXK_EPOLL:     return lx_epoll_poll(f);
	case LXK_SOCKET:    return lx_sock_poll(f->ref);
	case LXK_MQ:       return lx_mq_poll(f->ref);
	default:            return 0;
	}
}

int lx_wait(const void *key, uint64_t deadline)
{
	return ulx_proc_wait((uint64_t)(uintptr_t)key, deadline);
}

int lx_wait_events(uint64_t deadline)
{
	return lx_wait(&event_anchor, deadline);
}

void lx_wake_events(void)
{
	ulx_proc_wake((uint64_t)(uintptr_t)&event_anchor, WAKE_ALL);
}

void lx_wake(const void *key)
{
	ulx_proc_wake((uint64_t)(uintptr_t)key, WAKE_ALL);
	lx_wake_events();
}

/* ---- paths ---- */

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
			return lx_fd_get(dirfd) ? -LX_ENOTDIR : -LX_EBADF;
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

/* ---- stat ---- */

/* Copy a struct stat to user memory. */
static long put_stat(uint32_t mode, uint64_t ino, uint64_t size, uint64_t uaddr)
{
	struct lx_stat st;

	memset(&st, 0, sizeof(st));
	st.st_dev = 1;
	st.st_ino = ino;
	st.st_nlink = 1;
	st.st_mode = mode;
	st.st_size = size;
	st.st_blksize = LX_PAGE;
	st.st_blocks = (size + 511) / 512;
	if (ulx_user_copy_out(uaddr, &st, sizeof(st)) < 0)
		return -LX_EFAULT;
	return 0;
}

static long fill_stat(uint64_t ino, long uaddr)
{
	struct ulx_volume *v = get_volume();
	uint64_t size;
	uint32_t mode;
	int rc;

	if (!v)
		return -LX_ENODEV;
	rc = ulx_volume_stat(v, ino, &size, &mode);
	if (rc)
		return lx_errno(rc);
	return put_stat(mode, ino, size, (uint64_t)uaddr);
}

/* What a descriptor that is not a volume file reports as its mode. */
static uint32_t kind_mode(enum lx_kind kind)
{
	switch (kind) {
	case LXK_PIPE_R:
	case LXK_PIPE_W:  return S_IFIFO | 0600;
	case LXK_SOCKET:  return S_IFSOCK | 0777;
	case LXK_MQ:      return S_IFREG | 0600;
	case LXK_CONS_IN:
	case LXK_CONS_OUT: return S_IFCHR | 0620;
	default:          return S_IFCHR | 0600;    /* anonymous inodes */
	}
}

/* ---- open and close ---- */

long lx_openat(long dirfd, long upath, long flags, long mode)
{
	struct ulx_volume *v;
	struct lx_fdtab *t;
	uint64_t ino, size;
	uint32_t m;
	long rc, fd;
	int is_dir, slot = 0;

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
	if (is_dir) {
		/* keep the path, so names opened relative to this fd resolve */
		if (strlen(resolved) >= DIR_PATH)
			return -LX_ENAMETOOLONG;
		while (slot < DIR_SLOTS && t->dirs[slot][0])
			slot++;
		if (slot == DIR_SLOTS)
			return -LX_EMFILE;
	}
	fd = lx_fd_add(is_dir ? LXK_DIR : LXK_FILE, ino, (flags & O_CLOEXEC) != 0);
	if (fd < 0)
		return fd;
	if (is_dir) {
		memcpy(t->dirs[slot], resolved, strlen(resolved) + 1);
		t->f[fd].dslot = (uint8_t)slot;
	}
	return fd;
}

long lx_close(long fd)
{
	struct lx_file *f = lx_fd_get(fd);

	if (!f)
		return -LX_EBADF;
	entry_close(f);
	return 0;
}

/* ---- reading and writing ---- */

/* Copy up to count bytes of an open file, from *off, into the calling
 * process at uaddr, advancing *off.  Returns the bytes copied, or an error
 * if none were. */
static long copy_out_of(struct lx_file *f, uint64_t *off, uint64_t uaddr, long count)
{
	struct ulx_volume *v;
	long done = 0;

	if (f->kind == LXK_DIR)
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
		int rc = ulx_volume_read(v, f->ref, *off, io_chunk, want, &got);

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

/* The console: bytes go out in chunks, since the copy is from user memory. */
static long console_write(long uaddr, long count)
{
	char chunk[128];
	long done = 0;

	while (done < count) {
		size_t n = (size_t)(count - done) < sizeof(chunk)
			   ? (size_t)(count - done) : sizeof(chunk);

		if (ulx_user_copy_in(chunk, (uint64_t)uaddr + (uint64_t)done, n) < 0)
			return done ? done : -LX_EFAULT;
		ulx_console_write(chunk, n);
		done += (long)n;
	}
	return done;
}

long lx_read(long fd, long uaddr, long count)
{
	struct lx_file *f = lx_fd_get(fd);

	if (!f)
		return -LX_EBADF;
	switch (f->kind) {
	case LXK_FILE:
	case LXK_DIR:     return copy_out_of(f, &f->off, (uint64_t)uaddr, count);
	case LXK_CONS_IN: return 0;                  /* standard input is empty */
	case LXK_PIPE_R:  return lx_pipe_read(f, uaddr, count);
	case LXK_EVENTFD: return lx_evfd_read(f, uaddr, count);
	case LXK_TIMERFD: return lx_tfd_read(f, uaddr, count);
	case LXK_SOCKET:  return lx_recvfrom(fd, uaddr, count, 0, 0, 0);
	case LXK_MQ:      return -LX_EINVAL;        /* queues are sent to and received from */
	case LXK_CONS_OUT:
	case LXK_PIPE_W:  return -LX_EBADF;
	default:          return -LX_EINVAL;
	}
}

long lx_write(long fd, long uaddr, long count)
{
	struct lx_file *f = lx_fd_get(fd);

	if (!f)
		return -LX_EBADF;
	switch (f->kind) {
	case LXK_CONS_OUT: return count < 0 ? -LX_EINVAL : console_write(uaddr, count);
	case LXK_PIPE_W:   return lx_pipe_write(f, uaddr, count);
	case LXK_EVENTFD:  return lx_evfd_write(f, uaddr, count);
	case LXK_SOCKET:   return lx_sendto(fd, uaddr, count, 0, 0, 0);
	case LXK_MQ:       return -LX_EINVAL;
	case LXK_TIMERFD:
	case LXK_EPOLL:    return -LX_EINVAL;
	default:           return -LX_EBADF;      /* files are read-only */
	}
}

long lx_lseek(long fd, long off, long whence)
{
	struct lx_file *f = lx_fd_get(fd);
	int64_t base, n;
	uint64_t size;
	uint32_t mode;
	int rc;

	if (!f)
		return -LX_EBADF;
	if (f->kind != LXK_FILE && f->kind != LXK_DIR)
		return -LX_ESPIPE;
	if (f->kind == LXK_DIR) {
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
		rc = ulx_volume_stat(get_volume(), f->ref, &size, &mode);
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
	struct lx_file *f = lx_fd_get(fd);
	struct ulx_volume *v;
	uint8_t rec[288];
	long done = 0;

	if (!f)
		return -LX_EBADF;
	if (f->kind != LXK_DIR)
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
		int rc = ulx_volume_readdir(v, f->ref, &cookie, name, &nl, &ino, &type);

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
	struct lx_file *f = lx_fd_get(fd);

	if (!f)
		return -LX_EBADF;
	if (f->kind == LXK_FILE || f->kind == LXK_DIR)
		return fill_stat(f->ref, uaddr);
	return put_stat(kind_mode(f->kind), f->ref, 0, (uint64_t)uaddr);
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

/* ---- descriptor calls: duplicating, control ---- */

/* The copy of an entry, with its own close-on-exec flag.  A directory copy
 * shares the path slot, which stays until its last entry goes. */
static void dup_into(const struct lx_file *src, struct lx_file *dst, int cloexec)
{
	*dst = *src;
	dst->cloexec = (uint8_t)cloexec;
}

/* The copy goes in the lowest free descriptor at or above from. */
static long dup_lowest(long oldfd, long from, int cloexec)
{
	struct lx_file *src = lx_fd_get(oldfd);
	struct lx_fdtab *t;
	long fd;

	if (!src)
		return -LX_EBADF;
	if (from < 0 || from >= FD_MAX)
		return -LX_EINVAL;
	t = fdtab(0);
	for (fd = from; fd < FD_MAX && t->f[fd].kind != LXK_NONE; fd++)
		;
	if (fd == FD_MAX)
		return -LX_EMFILE;
	dup_into(src, &t->f[fd], cloexec);
	return fd;
}

/* The copy goes in newfd, which is closed first if it is open. */
static long dup_to(long oldfd, long newfd, int cloexec)
{
	struct lx_file *src = lx_fd_get(oldfd);
	struct lx_file *dst;

	if (!src || newfd < 0 || newfd >= FD_MAX)
		return -LX_EBADF;
	dst = &fdtab(1)->f[newfd];
	if (dst->kind != LXK_NONE)
		entry_close(dst);
	dup_into(src, dst, cloexec);
	return newfd;
}

LX_SYS(dup)  { return dup_lowest(a0, 0, 0); }

LX_SYS(dup2)
{
	if (a0 == a1)
		return lx_fd_get(a0) ? a1 : -LX_EBADF;
	return dup_to(a0, a1, 0);
}

LX_SYS(dup3)
{
	if (a0 == a1)
		return -LX_EINVAL;
	if (a2 & ~(long)O_CLOEXEC)
		return -LX_EINVAL;
	return dup_to(a0, a1, (a2 & O_CLOEXEC) != 0);
}

/* The access mode a descriptor reports for F_GETFL. */
static long access_mode(const struct lx_file *f)
{
	switch (f->kind) {
	case LXK_FILE:
	case LXK_DIR:
	case LXK_CONS_IN:
	case LXK_PIPE_R:   return 0;                /* O_RDONLY */
	case LXK_CONS_OUT:
	case LXK_PIPE_W:   return 1;                /* O_WRONLY */
	default:           return 2;                /* O_RDWR */
	}
}

long lx_fcntl(long fd, long cmd, long arg)
{
	struct lx_file *f = lx_fd_get(fd);

	if (!f)
		return -LX_EBADF;
	switch (cmd) {
	case LX_F_DUPFD:         return dup_lowest(fd, arg, 0);
	case LX_F_DUPFD_CLOEXEC: return dup_lowest(fd, arg, 1);
	case LX_F_GETFD:         return f->cloexec ? FD_CLOEXEC : 0;
	case LX_F_SETFD:
		f->cloexec = (arg & FD_CLOEXEC) != 0;
		return 0;
	case LX_F_GETFL:
		return access_mode(f) | (f->nonblock ? O_NONBLOCK : 0);
	case LX_F_SETFL:                /* the one status flag kept: O_NONBLOCK */
		f->nonblock = (arg & O_NONBLOCK) != 0;
		return 0;
	default:
		return -LX_EINVAL;
	}
}

/* Advisory locks are not tracked: the volume is read-only, so there is no
 * write to exclude.  The call succeeds for an open descriptor. */
long lx_flock(long fd, long op)
{
	return fd_is_open(fd) ? 0 : -LX_EBADF;
}

long lx_ftruncate(long fd, long len)
{
	if (!fd_is_open(fd))
		return -LX_EBADF;
	return -LX_EINVAL;                 /* not open for writing */
}

long lx_fallocate(long fd, long mode, long off, long len)
{
	if (!fd_is_open(fd))
		return -LX_EBADF;
	return -LX_EBADF;                  /* not open for writing */
}

/* Creating and removing names is refused: the volume is read-only. */
long lx_mkdir(long path, long mode)
{
	return -LX_EROFS;
}

long lx_unlink(long path)
{
	return -LX_EROFS;
}

/* The volume has no symbolic links: a path that exists is not a link. */
long lx_readlink(long dirfd, long path, long buf, long size)
{
	uint64_t ino;
	long rc = resolve(dirfd, path, &ino);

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
