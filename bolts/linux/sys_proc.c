// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * sys_proc.c - process identity, credentials, scheduling, resource limits
 * and signals.  The state lives in a page the process's mode state points to
 * (word ST_PSTATE); a process starts as root with no capabilities.
 *
 * Signals are never delivered: no handler runs.  A signal a process raises
 * for itself stays pending until a sigtimedwait takes it.  Nothing can raise
 * a signal for another process, so those calls return -ENOSYS.
 */
#include "linux.h"

#ifndef LX_EPERM
#define LX_EPERM 1
#endif
#ifndef LX_ESRCH
#define LX_ESRCH 3
#endif
#ifndef LX_EINTR
#define LX_EINTR 4
#endif
#ifndef LX_ECHILD
#define LX_ECHILD 10
#endif
#ifndef LX_EAGAIN
#define LX_EAGAIN 11
#endif
#ifndef LX_E2BIG
#define LX_E2BIG 7
#endif

#define NGROUPS_MAX 32
#define RLIM_N      16
#define RLIM_INF    (~0ULL)
#define SIG_BITS    64
#define SIGKILL     9
#define TICK_NS     10000000ULL
#define SS_DISABLE  2
#define MINSIGSTKSZ 2048
#define CAP_SYS_NICE     23
#define CAP_SYS_RESOURCE 24
#define SCHED_OTHER      0
#define SCHED_ATTR_SIZE  48
#define PRIO_PROCESS 0
#define PRIO_MAX     3

struct lx_pstate {
	uint64_t pending;               /* raised signals: bit n-1 is signal n */
	uint64_t altsp, altsize;        /* sigaltstack; size 0: disabled */
	uint32_t uid[4], gid[4];        /* real, effective, saved, fs */
	uint32_t ngroups;
	uint32_t groups[NGROUPS_MAX];
	uint64_t cap[3];                /* effective, permitted, inheritable */
	int32_t  nice;
	uint32_t personality;
	int      pgid, sid;             /* 0: not yet set, the pid is used */
	uint64_t rlim[RLIM_N][2];       /* cur, max */
};
_Static_assert(sizeof(struct lx_pstate) <= LX_PAGE, "pstate must fit a page");

struct lx_timespec { int64_t sec, nsec; };
struct lx_sigaltstack { uint64_t sp; int32_t flags; uint64_t size; };
struct lx_rlimit { uint64_t cur, max; };
struct lx_cap_header { uint32_t version; int32_t pid; };
struct lx_cap_data { uint32_t eff, perm, inh; };
struct lx_sched_attr {
	uint32_t size, policy;
	uint64_t flags;
	int32_t  nice;
	uint32_t priority;
	uint64_t runtime, deadline, period;
};

#define CAP_V1 0x19980330
#define CAP_V2 0x20071026
#define CAP_V3 0x20080522

static struct lx_pstate *ps(void)
{
	uint64_t *st = ulx_proc_state();

	if (!st[ST_PSTATE]) {
		struct lx_pstate *p = ulx_alloc_pages(1);

		if (!p)
			return NULL;
		for (unsigned i = 0; i < RLIM_N; i++)
			p->rlim[i][0] = p->rlim[i][1] = RLIM_INF;
		p->rlim[3][0] = p->rlim[3][1] = 8ULL << 20;   /* RLIMIT_STACK */
		p->rlim[7][0] = p->rlim[7][1] = 131;          /* RLIMIT_NOFILE */
		st[ST_PSTATE] = (uint64_t)(uintptr_t)p;
	}
	return (struct lx_pstate *)(uintptr_t)st[ST_PSTATE];
}

/* pid 0 and the caller's own pid both name this process */
static int is_self(long pid)
{
	return pid == 0 || pid == ulx_current_pid();
}

static int has_cap(struct lx_pstate *p, int bit)
{
	return (p->cap[0] >> bit) & 1;
}

static long put_u32(uint64_t uaddr, uint32_t v)
{
	return ulx_user_copy_out(uaddr, &v, sizeof v) < 0 ? -LX_EFAULT : 0;
}

#define SYS(name) \
	long lx_##name(long a0, long a1, long a2, long a3, long a4, long a5)

#define REFUSE(name, err) \
	SYS(name) \
	{ (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; \
	  return -(err); }

/* ---- process identity and groups ---- */

REFUSE(getppid, LX_ENOSYS)

/* ---- making and running processes ---- */

/* fork: the child is a copy of the caller (see ulx_proc_fork).  The child
 * returns 0 and the caller gets the child's pid. */
SYS(fork)
{
	int rc;

	(void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	rc = ulx_proc_fork();
	if (rc >= 0)
		return rc;
	return rc == ULX_ENOSYS ? -LX_ENOSYS : -LX_ENOMEM;
}

/* vfork is fork.  The parent is not suspended until the child execs or
 * exits, as Linux's vfork does, so a program that runs vfork and then
 * writes to memory the child shares would see a difference.  Children here
 * always have copies, which a program that execs or exits at once does not
 * notice. */
SYS(vfork)
{
	return lx_fork(a0, a1, a2, a3, a4, a5);
}

#define EXEC_PATH_MAX 4096
#define ARG_MAX_BYTES (32u << 10)   /* argv and envp strings together */
#define ARG_MAX_STRINGS 1024
#define LX_ENOEXEC    8
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_EMPTY_PATH       0x1000

/* One exec at a time: the kernel does not block in a call, so these serve
 * every call (as vfs.c's buffers do). */
static char exec_path[EXEC_PATH_MAX];
static char exec_strs[ARG_MAX_BYTES];

/* Copy the NUL-terminated string at uaddr into dst (room bytes).  Returns
 * its length, or -errno: too_long if it does not fit, EFAULT if unreadable. */
static long copy_cstr(uint64_t uaddr, char *dst, size_t room, long too_long)
{
	for (size_t i = 0; i < room; i++) {
		if (ulx_user_copy_in(&dst[i], uaddr + i, 1) < 0)
			return -LX_EFAULT;
		if (dst[i] == '\0')
			return (long)i;
	}
	return -too_long;
}

/* Copy the NULL-terminated vector of strings at uvec onto exec_strs, from
 * offset *used.  Returns the number of strings, or -errno. */
static long copy_vector(uint64_t uvec, size_t *used)
{
	if (!uvec)
		return 0;
	for (long n = 0; ; n++) {
		uint64_t uptr;
		long len;

		if (ulx_user_copy_in(&uptr, uvec + 8 * (uint64_t)n, sizeof uptr) < 0)
			return -LX_EFAULT;
		if (uptr == 0)
			return n;
		if (n == ARG_MAX_STRINGS)
			return -LX_E2BIG;
		len = copy_cstr(uptr, exec_strs + *used, ARG_MAX_BYTES - *used, LX_E2BIG);
		if (len < 0)
			return len;
		*used += (size_t)len + 1;
	}
}

/* The one exec path: the program is read from the volume (an absolute
 * path, or one from the root), and the image replaces the caller's. */
static long exec_program(uint64_t upath, uint64_t uargv, uint64_t uenvp)
{
	struct ulx_exec_args args;
	struct lx_mm *mm;
	uint8_t *img = NULL;
	size_t len = 0, used = 0;
	long argc, envc, rc;

	rc = copy_cstr(upath, exec_path, sizeof exec_path, LX_ENAMETOOLONG);
	if (rc < 0)
		return rc;
	argc = copy_vector(uargv, &used);
	if (argc < 0)
		return argc;
	envc = copy_vector(uenvp, &used);
	if (envc < 0)
		return envc;
	mm = lx_mm();                  /* made now, so a failure later changes nothing */
	if (!mm)
		return -LX_ENOMEM;
	if (lx_read_file(exec_path, &img, &len) != 0)
		return -LX_ENOENT;

	args.argc = (uint32_t)argc;
	args.envc = (uint32_t)envc;
	args.strs = exec_strs;
	args.len = used;
	rc = ulx_proc_exec(img, len, &args);
	ulx_free_pages(img, (len + LX_PAGE - 1) / LX_PAGE);
	if (rc == ULX_ENOMEM)
		return -LX_ENOMEM;
	if (rc < 0)
		return -LX_ENOEXEC;

	/* The new image has a new address space, so the old brk and mmap state
	 * is void.  Descriptors and credentials carry over. */
	mm->brk = 0;
	mm->mmap = 0;
	mm->init = 0;
	return 0;
}

SYS(execve)
{
	(void)a3; (void)a4; (void)a5;
	return exec_program((uint64_t)a0, (uint64_t)a1, (uint64_t)a2);
}

SYS(execveat)
{
	uint8_t first = 0;
	long flags = a4;

	(void)a5;
	if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))
		return -LX_EINVAL;
	if (flags & AT_EMPTY_PATH)      /* running an open file: not supported */
		return -LX_ENOSYS;
	if (a0 != LX_AT_FDCWD) {        /* a relative path to an open directory */
		if (ulx_user_copy_in(&first, (uint64_t)a1, 1) < 0)
			return -LX_EFAULT;
		if (first != '/')
			return -LX_ENOSYS;
	}
	return exec_program((uint64_t)a1, (uint64_t)a2, (uint64_t)a3);
}

/* ---- waiting for children ---- */

#define WNOHANG      0x1
#define WUNTRACED    0x2        /* no child stops, so none matches */
#define WEXITED      0x4
#define WCONTINUED   0x8        /* no child continues, so none matches */
#define WNOWAIT      0x01000000
#define __WALL       0x40000000
#define __WCLONE     0x80000000
#define P_ALL        0
#define P_PID        1
#define SIGCHLD_NUM  17
#define CLD_EXITED   1
#define RUSAGE_BYTES 144        /* struct rusage: no CPU time is accounted */

/* siginfo_t as waitid fills it for SIGCHLD: 128 bytes on x86_64. */
struct lx_siginfo {
	int32_t signo, errno_, code, pad;
	int32_t pid;                /* the union starts at 16 */
	uint32_t uid;
	int32_t status;
	uint8_t rest[128 - 28];
};
_Static_assert(sizeof(struct lx_siginfo) == 128, "siginfo_t is 128 bytes");

/* Can len bytes at the caller's uaddr be written?  Checked before a wait
 * reaps a child, so a bad pointer does not lose the child's status. */
static bool user_writable(uint64_t uaddr, size_t len)
{
	uint8_t buf[RUSAGE_BYTES];

	return len <= sizeof buf && ulx_user_copy_in(buf, uaddr, len) == 0 &&
	       ulx_user_copy_out(uaddr, buf, len) == 0;
}

static int clear_rusage(uint64_t uaddr)
{
	uint8_t zero[RUSAGE_BYTES] = { 0 };

	return ulx_user_copy_out(uaddr, zero, sizeof zero);
}

/* Wait for a child (pid -1 is any).  Returns its pid; 0 when nohang is set
 * and none has exited; or -errno.  Sleeps until a child exits otherwise. */
static long wait_child(int pid, int *status, int peek, bool nohang)
{
	for (;;) {
		int rc = ulx_proc_wait_child(pid, status, peek);

		if (rc != 0)
			return rc > 0 ? rc : -LX_ECHILD;
		if (nohang)
			return 0;
		ulx_proc_wait(ULX_WAIT_CHILDREN, 0);   /* woken by a child's exit */
	}
}

SYS(wait4)
{
	long pid = a0;
	uint64_t ustatus = (uint64_t)a1;
	long options = a2;
	uint64_t urusage = (uint64_t)a3;
	int status = 0;
	long rc;

	if (options & ~(WNOHANG | WUNTRACED | WCONTINUED | __WALL | __WCLONE))
		return -LX_EINVAL;
	/* Process groups are not tracked for children, so only a pid or any. */
	if (pid == 0 || pid < -1 || pid > 0x7fffffffL)
		return -LX_EINVAL;
	if ((ustatus && !user_writable(ustatus, sizeof(uint32_t))) ||
	    (urusage && !user_writable(urusage, RUSAGE_BYTES)))
		return -LX_EFAULT;
	rc = wait_child((int)pid, &status, 0, options & WNOHANG);
	if (rc > 0 && ustatus &&
	    put_u32(ustatus, (uint32_t)((status & 0xff) << 8)) < 0)   /* wait's encoding */
		return -LX_EFAULT;
	if (rc > 0 && urusage && clear_rusage(urusage) < 0)
		return -LX_EFAULT;
	return rc;
}

SYS(waitid)
{
	long idtype = a0;
	long id = a1;
	uint64_t uinfo = (uint64_t)a2;
	long options = a3;
	uint64_t urusage = (uint64_t)a4;
	struct lx_siginfo si;
	int status = 0;
	long rc;
	int pid;

	if (options & ~(WNOHANG | WUNTRACED | WEXITED | WCONTINUED | WNOWAIT | __WALL | __WCLONE))
		return -LX_EINVAL;
	if (!(options & WEXITED))            /* only exits are ever reported */
		return -LX_EINVAL;
	if (idtype == P_ALL)
		pid = -1;
	else if (idtype == P_PID && id > 0 && id <= 0x7fffffffL)
		pid = (int)id;
	else                                  /* process groups and pidfds */
		return -LX_EINVAL;
	if ((uinfo && !user_writable(uinfo, sizeof si)) ||
	    (urusage && !user_writable(urusage, RUSAGE_BYTES)))
		return -LX_EFAULT;
	rc = wait_child(pid, &status, (options & WNOWAIT) != 0, options & WNOHANG);
	if (rc < 0)
		return rc;

	memset(&si, 0, sizeof si);          /* all zero when nothing has exited */
	if (rc > 0) {
		si.signo = SIGCHLD_NUM;
		si.code = CLD_EXITED;
		si.pid = (int32_t)rc;
		si.status = status;
	}
	if (uinfo && ulx_user_copy_out(uinfo, &si, sizeof si) < 0)
		return -LX_EFAULT;
	if (urusage && clear_rusage(urusage) < 0)
		return -LX_EFAULT;
	return 0;
}

static long pgid_of(void)
{
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	return p->pgid ? p->pgid : ulx_current_pid();
}

SYS(getpgrp)
{
	return pgid_of();
}

SYS(getpgid)
{
	long pid = a0;
	return is_self(pid) ? pgid_of() : -LX_ENOSYS;
}

SYS(getsid)
{
	long pid = a0;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	if (!is_self(pid))
		return -LX_ENOSYS;
	return p->sid ? p->sid : ulx_current_pid();
}

/* A process may only lead a group named after its own pid. */
SYS(setpgid)
{
	long pid = a0;
	long pgid = a1;
	struct lx_pstate *p = ps();
	long me = ulx_current_pid();

	if (!p)
		return -LX_ENOMEM;
	if (!is_self(pid))
		return -LX_ENOSYS;
	if (pgid == 0)
		pgid = me;
	if (pgid < 0)
		return -LX_EINVAL;
	if (pgid != me)
		return -LX_EPERM;
	p->pgid = (int)pgid;
	return 0;
}

SYS(setsid)
{
	struct lx_pstate *p = ps();
	long me = ulx_current_pid();

	if (!p)
		return -LX_ENOMEM;
	if (pgid_of() == me)
		return -LX_EPERM;             /* already a group leader */
	p->pgid = p->sid = (int)me;
	return me;
}

/* ---- credentials: the ids the caller sets are stored and read back ---- */

#define KEEP 0xffffffffu                 /* -1 as a uid or gid: no change */

static long set_id(uint32_t *ids, long a, uint32_t which)
{
	if ((uint32_t)a != KEEP)
		ids[which] = (uint32_t)a;
	return 0;
}

SYS(setuid)
{
	long uid = a0;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	if ((uint32_t)uid == KEEP)
		return -LX_EINVAL;
	p->uid[0] = p->uid[1] = p->uid[2] = p->uid[3] = (uint32_t)uid;
	return 0;
}

SYS(setgid)
{
	long gid = a0;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	if ((uint32_t)gid == KEEP)
		return -LX_EINVAL;
	p->gid[0] = p->gid[1] = p->gid[2] = p->gid[3] = (uint32_t)gid;
	return 0;
}

/* setreuid: the saved uid follows the effective uid when the call changes
 * either id, as Linux does. */
SYS(setreuid)
{
	long ruid = a0;
	long euid = a1;
	struct lx_pstate *p = ps();
	uint32_t old = p ? p->uid[0] : 0;

	if (!p)
		return -LX_ENOMEM;
	set_id(p->uid, ruid, 0);
	set_id(p->uid, euid, 1);
	if ((uint32_t)ruid != KEEP || ((uint32_t)euid != KEEP && (uint32_t)euid != old))
		p->uid[2] = p->uid[1];
	p->uid[3] = p->uid[1];
	return 0;
}

SYS(setregid)
{
	long rgid = a0;
	long egid = a1;
	struct lx_pstate *p = ps();
	uint32_t old = p ? p->gid[0] : 0;

	if (!p)
		return -LX_ENOMEM;
	set_id(p->gid, rgid, 0);
	set_id(p->gid, egid, 1);
	if ((uint32_t)rgid != KEEP || ((uint32_t)egid != KEEP && (uint32_t)egid != old))
		p->gid[2] = p->gid[1];
	p->gid[3] = p->gid[1];
	return 0;
}

SYS(setresuid)
{
	long ruid = a0;
	long euid = a1;
	long suid = a2;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	set_id(p->uid, ruid, 0);
	set_id(p->uid, euid, 1);
	set_id(p->uid, suid, 2);
	p->uid[3] = p->uid[1];
	return 0;
}

SYS(setresgid)
{
	long rgid = a0;
	long egid = a1;
	long sgid = a2;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	set_id(p->gid, rgid, 0);
	set_id(p->gid, egid, 1);
	set_id(p->gid, sgid, 2);
	p->gid[3] = p->gid[1];
	return 0;
}

/* setfsuid and setfsgid always return the previous value. */
SYS(setfsuid)
{
	long uid = a0;
	struct lx_pstate *p = ps();
	uint32_t old;

	if (!p)
		return -LX_ENOMEM;
	old = p->uid[3];
	set_id(p->uid, uid, 3);
	return old;
}

SYS(setfsgid)
{
	long gid = a0;
	struct lx_pstate *p = ps();
	uint32_t old;

	if (!p)
		return -LX_ENOMEM;
	old = p->gid[3];
	set_id(p->gid, gid, 3);
	return old;
}

SYS(getresuid)
{
	long ruid = a0;
	long euid = a1;
	long suid = a2;
	struct lx_pstate *p = ps();
	long rc;

	if (!p)
		return -LX_ENOMEM;
	if ((rc = put_u32((uint64_t)ruid, p->uid[0])) || (rc = put_u32((uint64_t)euid, p->uid[1])))
		return rc;
	return put_u32((uint64_t)suid, p->uid[2]);
}

SYS(getresgid)
{
	long rgid = a0;
	long egid = a1;
	long sgid = a2;
	struct lx_pstate *p = ps();
	long rc;

	if (!p)
		return -LX_ENOMEM;
	if ((rc = put_u32((uint64_t)rgid, p->gid[0])) || (rc = put_u32((uint64_t)egid, p->gid[1])))
		return rc;
	return put_u32((uint64_t)sgid, p->gid[2]);
}

SYS(getgroups)
{
	long size = a0;
	long list = a1;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	if (size == 0)
		return p->ngroups;
	if (size < (long)p->ngroups)
		return -LX_EINVAL;
	if (ulx_user_copy_out((uint64_t)list, p->groups, p->ngroups * 4) < 0)
		return -LX_EFAULT;
	return p->ngroups;
}

SYS(setgroups)
{
	long size = a0;
	long list = a1;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	if (size < 0 || size > NGROUPS_MAX)
		return -LX_EINVAL;
	if (size && ulx_user_copy_in(p->groups, (uint64_t)list, size * 4) < 0)
		return -LX_EFAULT;
	p->ngroups = (uint32_t)size;
	return 0;
}

/* capabilities: v1 has one 32-bit word per set, v2 and v3 have two */
static long cap_words(long version)
{
	if (version == CAP_V1)
		return 1;
	if (version == CAP_V2 || version == CAP_V3)
		return 2;
	return 0;
}

static long cap_header(long uhdr, struct lx_cap_header *h, struct lx_pstate *p)
{
	if (ulx_user_copy_in(h, (uint64_t)uhdr, sizeof *h) < 0)
		return -LX_EFAULT;
	if (h->pid != 0 && h->pid != ulx_current_pid())
		return -LX_ENOSYS;
	if (!cap_words(h->version)) {
		h->version = CAP_V3;
		ulx_user_copy_out((uint64_t)uhdr, h, sizeof *h);
		return -LX_EINVAL;
	}
	return p ? 0 : -LX_ENOMEM;
}

SYS(capget)
{
	long uhdr = a0;
	long udata = a1;
	struct lx_pstate *p = ps();
	struct lx_cap_header h;
	struct lx_cap_data d[2];
	long rc;

	if (!p)
		return -LX_ENOMEM;
	rc = cap_header(uhdr, &h, p);
	if (rc || !udata)
		return rc;
	for (int i = 0; i < cap_words(h.version); i++) {
		d[i].eff = (uint32_t)(p->cap[0] >> (32 * i));
		d[i].perm = (uint32_t)(p->cap[1] >> (32 * i));
		d[i].inh = (uint32_t)(p->cap[2] >> (32 * i));
	}
	if (ulx_user_copy_out((uint64_t)udata, d, sizeof(d[0]) * cap_words(h.version)) < 0)
		return -LX_EFAULT;
	return 0;
}

/* capset: permitted may only shrink, and effective must stay inside it */
SYS(capset)
{
	long uhdr = a0;
	long udata = a1;
	struct lx_pstate *p = ps();
	struct lx_cap_header h;
	struct lx_cap_data d[2];
	uint64_t cap[3];
	int n;
	long rc;

	if (!p)
		return -LX_ENOMEM;
	rc = cap_header(uhdr, &h, p);
	if (rc)
		return rc;
	n = (int)cap_words(h.version);
	if (ulx_user_copy_in(d, (uint64_t)udata, sizeof(d[0]) * n) < 0)
		return -LX_EFAULT;
	for (int k = 0; k < 3; k++) {
		cap[k] = p->cap[k];
		for (int i = 0; i < n; i++) {
			uint64_t word = (k == 0 ? d[i].eff : k == 1 ? d[i].perm : d[i].inh);
			uint64_t mask = 0xffffffffULL << (32 * i);

			cap[k] = (cap[k] & ~mask) | (word << (32 * i));
		}
	}
	if (cap[1] & ~p->cap[1] || cap[0] & ~cap[1])
		return -LX_EPERM;
	p->cap[0] = cap[0];
	p->cap[1] = cap[1];
	p->cap[2] = cap[2];
	return 0;
}

SYS(personality)
{
	long persona = a0;
	struct lx_pstate *p = ps();
	uint32_t old;

	if (!p)
		return -LX_ENOMEM;
	old = p->personality;
	if ((uint32_t)persona != 0xffffffffu)
		p->personality = (uint32_t)persona;
	return old;
}

/* ---- scheduling: one CPU, one policy (SCHED_OTHER) ---- */

SYS(sched_setparam)
{
	long pid = a0;
	long uparam = a1;
	int32_t prio;

	if (!is_self(pid))
		return -LX_ENOSYS;
	if (ulx_user_copy_in(&prio, (uint64_t)uparam, sizeof prio) < 0)
		return -LX_EFAULT;
	return prio == 0 ? 0 : -LX_EINVAL;
}

SYS(sched_getparam)
{
	long pid = a0;
	long uparam = a1;
	int32_t prio = 0;

	if (!is_self(pid))
		return -LX_ENOSYS;
	return ulx_user_copy_out((uint64_t)uparam, &prio, sizeof prio) < 0 ? -LX_EFAULT : 0;
}

SYS(sched_getscheduler)
{
	long pid = a0;
	return is_self(pid) ? SCHED_OTHER : -LX_ENOSYS;
}

SYS(sched_setattr)
{
	long pid = a0;
	long uattr = a1;
	long flags = a2;
	struct lx_pstate *p = ps();
	struct lx_sched_attr a;

	if (!p)
		return -LX_ENOMEM;
	if (!is_self(pid))
		return -LX_ENOSYS;
	if (flags)
		return -LX_EINVAL;
	if (ulx_user_copy_in(&a, (uint64_t)uattr, SCHED_ATTR_SIZE) < 0)
		return -LX_EFAULT;
	if (a.size < SCHED_ATTR_SIZE || a.policy != SCHED_OTHER || a.priority != 0)
		return -LX_EINVAL;
	if (a.nice < -20 || a.nice > 19)
		return -LX_EINVAL;
	if (a.nice < p->nice && !has_cap(p, CAP_SYS_NICE))
		return -LX_EPERM;
	p->nice = a.nice;
	return 0;
}

SYS(sched_getattr)
{
	long pid = a0;
	long uattr = a1;
	long size = a2;
	long flags = a3;
	struct lx_pstate *p = ps();
	struct lx_sched_attr a = { 0 };

	if (!p)
		return -LX_ENOMEM;
	if (!is_self(pid))
		return -LX_ENOSYS;
	if (flags || size < SCHED_ATTR_SIZE)
		return -LX_EINVAL;
	a.size = SCHED_ATTR_SIZE;
	a.policy = SCHED_OTHER;
	a.nice = p->nice;
	return ulx_user_copy_out((uint64_t)uattr, &a, SCHED_ATTR_SIZE) < 0 ? -LX_EFAULT : 0;
}

/* SCHED_OTHER has priorities 0 only; no real-time policy exists here. */
SYS(sched_get_priority_max)
{
	long policy = a0;
	return policy == SCHED_OTHER ? 0 : -LX_EINVAL;
}

SYS(sched_get_priority_min)
{
	long policy = a0;
	return policy == SCHED_OTHER ? 0 : -LX_EINVAL;
}

SYS(sched_rr_get_interval)
{
	long pid = a0;
	long uts = a1;
	struct lx_timespec ts = { 0, (int64_t)TICK_NS };

	if (!is_self(pid))
		return -LX_ENOSYS;
	return ulx_user_copy_out((uint64_t)uts, &ts, sizeof ts) < 0 ? -LX_EFAULT : 0;
}

SYS(getpriority)
{
	long which = a0;
	long who = a1;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	if (which < PRIO_PROCESS || which > PRIO_MAX - 1)
		return -LX_EINVAL;
	if (!is_self(who))
		return -LX_ENOSYS;
	return 20 - p->nice;             /* the kernel's encoding of nice */
}

SYS(getcpu)
{
	long ucpu = a0;
	long unode = a1;
	long tcache = a2;
	uint32_t zero = 0;

	(void)tcache;
	if (ucpu && ulx_user_copy_out((uint64_t)ucpu, &zero, sizeof zero) < 0)
		return -LX_EFAULT;
	if (unode && ulx_user_copy_out((uint64_t)unode, &zero, sizeof zero) < 0)
		return -LX_EFAULT;
	return 0;
}

/* ---- resource limits ---- */

SYS(getrlimit)
{
	long res = a0;
	long urlim = a1;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	if (res < 0 || res >= RLIM_N)
		return -LX_EINVAL;
	return ulx_user_copy_out((uint64_t)urlim, p->rlim[res], sizeof p->rlim[res]) < 0
	       ? -LX_EFAULT : 0;
}

SYS(setrlimit)
{
	long res = a0;
	long urlim = a1;
	struct lx_pstate *p = ps();
	struct lx_rlimit r;

	if (!p)
		return -LX_ENOMEM;
	if (res < 0 || res >= RLIM_N)
		return -LX_EINVAL;
	if (ulx_user_copy_in(&r, (uint64_t)urlim, sizeof r) < 0)
		return -LX_EFAULT;
	if (r.cur > r.max)
		return -LX_EINVAL;
	if (r.max > p->rlim[res][1] && !has_cap(p, CAP_SYS_RESOURCE))
		return -LX_EPERM;
	p->rlim[res][0] = r.cur;
	p->rlim[res][1] = r.max;
	return 0;
}

/* ---- signals ---- */

/* Take the lowest pending signal in set, or return 0. */
static long take_pending(struct lx_pstate *p, uint64_t set)
{
	uint64_t m = p->pending & set;

	if (!m)
		return 0;
	p->pending &= ~(1ULL << __builtin_ctzll(m));
	return __builtin_ctzll(m) + 1;
}

static long write_siginfo(long uinfo, long sig)
{
	uint8_t info[128] = { 0 };
	int32_t *w = (int32_t *)info;

	if (!uinfo)
		return 0;
	w[0] = (int32_t)sig;
	w[2] = 0;                        /* SI_USER */
	w[4] = ulx_current_pid();        /* si_pid */
	return ulx_user_copy_out((uint64_t)uinfo, info, sizeof info) < 0 ? -LX_EFAULT : 0;
}

/* The one signal path: a signal for this process is recorded as pending. */
static long signal_pid(long pid, long sig)
{
	struct lx_pstate *p = ps();

	if (sig < 0 || sig > SIG_BITS)
		return -LX_EINVAL;
	if (pid != ulx_current_pid())
		return -LX_ENOSYS;
	if (sig == 0)
		return 0;
	if (sig == SIGKILL)
		ulx_proc_exit(128 + SIGKILL);
	if (!p)
		return -LX_ENOMEM;
	p->pending |= 1ULL << (sig - 1);
	return 0;
}

SYS(kill)
{
	long pid = a0;
	long sig = a1;
	return signal_pid(pid, sig);
}

SYS(tkill)
{
	long tid = a0;
	long sig = a1;
	return tid > 0 ? signal_pid(tid, sig) : -LX_EINVAL;
}

SYS(tgkill)
{
	long tgid = a0;
	long tid = a1;
	long sig = a2;
	(void)tgid;
	return tid > 0 ? signal_pid(tid, sig) : -LX_EINVAL;
}

SYS(rt_sigqueueinfo)
{
	long pid = a0;
	long sig = a1;
	long uinfo = a2;
	uint8_t info[128];

	if (ulx_user_copy_in(info, (uint64_t)uinfo, sizeof info) < 0)
		return -LX_EFAULT;
	return signal_pid(pid, sig);
}

SYS(rt_tgsigqueueinfo)
{
	long tgid = a0;
	long tid = a1;
	long sig = a2;
	long uinfo = a3;
	uint8_t info[128];

	(void)tgid;
	if (ulx_user_copy_in(info, (uint64_t)uinfo, sizeof info) < 0)
		return -LX_EFAULT;
	return tid > 0 ? signal_pid(tid, sig) : -LX_EINVAL;
}

SYS(rt_sigpending)
{
	long uset = a0;
	long size = a1;
	struct lx_pstate *p = ps();

	if (!p)
		return -LX_ENOMEM;
	if (size != 8)
		return -LX_EINVAL;
	return ulx_user_copy_out((uint64_t)uset, &p->pending, 8) < 0 ? -LX_EFAULT : 0;
}

/* Waits for a pending signal in the set.  With a zero timeout, or a timeout
 * that runs out, it returns -EAGAIN.  With no timeout it would wait for a
 * signal that nothing can raise, so it returns -ENOSYS instead. */
SYS(rt_sigtimedwait)
{
	long uset = a0;
	long uinfo = a1;
	long uts = a2;
	long size = a3;
	struct lx_pstate *p = ps();
	struct lx_timespec ts;
	uint64_t set;
	long n, ticks;

	if (!p)
		return -LX_ENOMEM;
	if (size != 8)
		return -LX_EINVAL;
	if (ulx_user_copy_in(&set, (uint64_t)uset, 8) < 0)
		return -LX_EFAULT;
	if ((n = take_pending(p, set)) != 0)
		return write_siginfo(uinfo, n) ? -LX_EFAULT : n;
	if (!uts)
		return -LX_ENOSYS;
	if (ulx_user_copy_in(&ts, (uint64_t)uts, sizeof ts) < 0)
		return -LX_EFAULT;
	if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
		return -LX_EINVAL;
	ticks = ts.sec * 100 + (ts.nsec + TICK_NS - 1) / TICK_NS;
	if (ticks == 0)
		return -LX_EAGAIN;
	/* the key is a kernel address, so no user futex can wake it */
	ulx_proc_wait((uint64_t)(uintptr_t)p, ulx_ticks() + (uint64_t)ticks);
	if ((n = take_pending(p, set)) != 0)
		return write_siginfo(uinfo, n) ? -LX_EFAULT : n;
	return -LX_EAGAIN;
}

REFUSE(rt_sigsuspend, LX_ENOSYS)     /* a handler would have to run */
REFUSE(pause, LX_ENOSYS)
REFUSE(rt_sigreturn, LX_ENOSYS)      /* there is never a signal frame */
REFUSE(pidfd_send_signal, LX_ENOSYS) /* no pidfd objects exist */

SYS(sigaltstack)
{
	long uss = a0;
	long uoss = a1;
	struct lx_pstate *p = ps();
	struct lx_sigaltstack s;

	if (!p)
		return -LX_ENOMEM;
	if (uoss) {
		s.sp = p->altsp;
		s.flags = p->altsize ? 0 : SS_DISABLE;
		s.size = p->altsize;
		if (ulx_user_copy_out((uint64_t)uoss, &s, sizeof s) < 0)
			return -LX_EFAULT;
	}
	if (!uss)
		return 0;
	if (ulx_user_copy_in(&s, (uint64_t)uss, sizeof s) < 0)
		return -LX_EFAULT;
	if (s.flags & ~SS_DISABLE)
		return -LX_EINVAL;
	if (s.flags & SS_DISABLE) {
		p->altsp = p->altsize = 0;
		return 0;
	}
	if (s.size < MINSIGSTKSZ)
		return -LX_ENOMEM;
	p->altsp = s.sp;
	p->altsize = s.size;
	return 0;
}
