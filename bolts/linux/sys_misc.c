// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * sys_misc.c - keyrings, seccomp, sysinfo, membarrier, and the calls that
 * name a subsystem unlax does not have.
 *
 * Keys and keyrings belong to the whole system.  Capabilities are always
 * empty (see sys_proc.c: capset can only shrink them), so a call that needs
 * one fails with -EPERM.  A call for a subsystem that does not exist (BPF,
 * perf events, kexec, module loading, ptrace, namespaces, NUMA policy, I/O
 * priority, ...) returns -ENOSYS.
 */
#include "linux.h"

#define SYS(name) \
	long lx_##name(long a0, long a1, long a2, long a3, long a4, long a5)

#define REFUSE(name, err) \
	SYS(name) \
	{ (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; \
	  return -(err); }

#ifndef LX_EPERM
#define LX_EPERM 1
#endif
#ifndef LX_ESRCH
#define LX_ESRCH 3
#endif
#ifndef LX_EINTR
#define LX_EINTR 4
#endif
#ifndef LX_ENOSPC
#define LX_ENOSPC 28
#endif
#ifndef LX_ENODEV
#define LX_ENODEV 19
#endif
#ifndef LX_EOPNOTSUPP
#define LX_EOPNOTSUPP 95
#endif
#ifndef LX_ENOKEY
#define LX_ENOKEY 126
#endif
#ifndef LX_EKEYREVOKED
#define LX_EKEYREVOKED 128
#endif
#ifndef LX_EACCES
#define LX_EACCES 13
#endif

/* ---- keyrings ---- */

#define KEY_SLOTS   64
#define KEY_TYPE    16
#define KEY_DESC    64
#define KEY_PAYLOAD 256
#define KEY_RING_MAX 16
#define KEY_SERIAL_FIRST 100

/* Special keyring ids, counted down from -1 as Linux numbers them. */
#define KEY_SPEC_THREAD  (-1)
#define KEY_SPEC_PROCESS (-2)
#define KEY_SPEC_SESSION (-3)
#define KEY_SPEC_USER    (-4)
#define KEY_SPEC_USER_SESSION (-5)
#define KEY_SPEC_GROUP   (-6)
#define KEY_SPEC_MAX     6

#define KEYCTL_GET_KEYRING_ID   0
#define KEYCTL_JOIN_SESSION_KEYRING 1
#define KEYCTL_UPDATE           2
#define KEYCTL_REVOKE           3
#define KEYCTL_DESCRIBE         6
#define KEYCTL_CLEAR            7
#define KEYCTL_LINK             8
#define KEYCTL_UNLINK           9
#define KEYCTL_SEARCH           10
#define KEYCTL_READ             11

struct key {
	int used, is_ring, revoked;
	int32_t serial;
	char type[KEY_TYPE];
	char desc[KEY_DESC];
	uint32_t plen;
	uint8_t payload[KEY_PAYLOAD];
	int nlinks;
	int32_t links[KEY_RING_MAX];    /* a keyring: the serials it holds */
};
static struct key keys[KEY_SLOTS];
static int32_t next_serial = KEY_SERIAL_FIRST;

/* a keyring by special id, created on first use */
static struct key *special_ring(long id)
{
	static struct key *spec[KEY_SPEC_MAX];
	int i = (int)(-id) - 1;

	if (spec[i] && spec[i]->used)
		return spec[i];
	for (int k = 0; k < KEY_SLOTS; k++) {
		if (keys[k].used)
			continue;
		memset(&keys[k], 0, sizeof keys[k]);
		keys[k].used = 1;
		keys[k].is_ring = 1;
		keys[k].serial = next_serial++;
		memcpy(keys[k].type, "keyring", 8);
		spec[i] = &keys[k];
		return spec[i];
	}
	return NULL;
}

static struct key *key_by_serial(long id)
{
	if (id < 0)
		return id >= -KEY_SPEC_MAX ? special_ring(id) : NULL;
	for (int i = 0; i < KEY_SLOTS; i++)
		if (keys[i].used && keys[i].serial == id)
			return &keys[i];
	return NULL;
}

/* A keyring to hold keys in, which must really be a keyring. */
static struct key *ring_arg(long id, long *err)
{
	struct key *k = key_by_serial(id);

	if (!k) {
		*err = -LX_ENOENT;
		return NULL;
	}
	if (!k->is_ring) {
		*err = -LX_ENOTDIR;
		return NULL;
	}
	return k;
}

static int ring_holds(const struct key *r, int32_t serial)
{
	for (int i = 0; i < r->nlinks; i++)
		if (r->links[i] == serial)
			return 1;
	return 0;
}

static long ring_link(struct key *r, struct key *k)
{
	if (ring_holds(r, k->serial))
		return 0;
	if (r->nlinks == KEY_RING_MAX)
		return -LX_ENOSPC;
	r->links[r->nlinks++] = k->serial;
	return 0;
}

/* Copy a NUL-terminated string of at most max-1 bytes into buf. */
static long copy_name(uint64_t uaddr, char *buf, size_t max)
{
	size_t n = 0;

	for (;;) {
		uint8_t c;

		if (n == max)
			return -LX_EINVAL;
		if (ulx_user_copy_in(&c, uaddr + n, 1) < 0)
			return -LX_EFAULT;
		buf[n] = (char)c;
		if (!c)
			return (long)n;
		n++;
	}
}

static struct key *find_in(struct key *r, const char *type, const char *desc, int depth)
{
	for (int i = 0; i < r->nlinks; i++) {
		struct key *k = key_by_serial(r->links[i]);

		if (!k)
			continue;
		if (!k->is_ring && !k->revoked && !strcmp(k->type, type) && !strcmp(k->desc, desc))
			return k;
		if (k->is_ring && depth > 0) {
			struct key *f = find_in(k, type, desc, depth - 1);

			if (f)
				return f;
		}
	}
	return NULL;
}

SYS(add_key)
{
	char type[KEY_TYPE], desc[KEY_DESC];
	struct key *r, *k = NULL;
	long n, err = 0;
	int is_ring;

	if ((n = copy_name(a0, type, sizeof type)) < 0)
		return n;
	if (strcmp(type, "keyring") && strcmp(type, "user") && strcmp(type, "logon"))
		return -LX_ENODEV;
	if ((n = copy_name(a1, desc, sizeof desc)) < 0)
		return n;
	is_ring = !strcmp(type, "keyring");
	if (is_ring && (a2 || a3))
		return -LX_EINVAL;
	if (a3 > KEY_PAYLOAD)
		return -LX_EINVAL;           /* longer payloads are not kept */
	r = ring_arg(a4, &err);
	if (!r)
		return err;
	for (int i = 0; i < KEY_SLOTS && !k; i++)
		if (keys[i].used && !keys[i].revoked && !strcmp(keys[i].type, type) &&
		    !strcmp(keys[i].desc, desc) && ring_holds(r, keys[i].serial))
			k = &keys[i];
	if (!k) {
		for (int i = 0; i < KEY_SLOTS && !k; i++)
			if (!keys[i].used)
				k = &keys[i];
		if (!k)
			return -LX_ENOSPC;
		memset(k, 0, sizeof *k);
		k->used = 1;
		k->is_ring = is_ring;
		k->serial = next_serial++;
		memcpy(k->type, type, sizeof k->type);
		memcpy(k->desc, desc, sizeof k->desc);
		if ((err = ring_link(r, k)) < 0) {
			k->used = 0;
			return err;
		}
	}
	if (!is_ring && a2 && a3) {
		if (ulx_user_copy_in(k->payload, a2, a3) < 0)
			return -LX_EFAULT;
		k->plen = (uint32_t)a3;
	}
	return k->serial;
}

SYS(request_key)
{
	char type[KEY_TYPE], desc[KEY_DESC];
	struct key *f = NULL;
	long n;

	if ((n = copy_name(a0, type, sizeof type)) < 0)
		return n;
	if ((n = copy_name(a1, desc, sizeof desc)) < 0)
		return n;
	for (int i = 0; i < KEY_SLOTS && !f; i++)
		if (keys[i].used && !keys[i].is_ring && !keys[i].revoked &&
		    !strcmp(keys[i].type, type) && !strcmp(keys[i].desc, desc))
			f = &keys[i];
	if (!f)
		return -LX_ENOKEY;           /* no upcall program exists to make one */
	return f->serial;
}

static long keyctl_join(uint64_t uname)
{
	char name[KEY_DESC];
	struct key *k = NULL;
	long n;

	if (uname) {
		if ((n = copy_name(uname, name, sizeof name)) < 0)
			return n;
	} else {
		name[0] = '\0';
	}
	for (int i = 0; i < KEY_SLOTS && !k; i++)
		if (keys[i].used && keys[i].is_ring && !strcmp(keys[i].desc, name))
			k = &keys[i];
	if (!k) {
		for (int i = 0; i < KEY_SLOTS && !k; i++)
			if (!keys[i].used)
				k = &keys[i];
		if (!k)
			return -LX_ENOSPC;
		memset(k, 0, sizeof *k);
		k->used = 1;
		k->is_ring = 1;
		k->serial = next_serial++;
		memcpy(k->type, "keyring", 8);
		memcpy(k->desc, name, sizeof k->desc);
	}
	return k->serial;
}

/* Describe a key the way Linux does: type;uid;gid;perm;description.  The
 * ids are root's, and the permissions are not kept, so perm is reported as
 * the zero mask. */
static long keyctl_describe(struct key *k, uint64_t ubuf, long buflen)
{
	char text[KEY_TYPE + KEY_DESC + 32];
	int n;

	n = 0;
	for (const char *s = k->type; *s; s++)
		text[n++] = *s;
	text[n++] = ';';
	text[n++] = '0'; text[n++] = ';'; text[n++] = '0'; text[n++] = ';';
	text[n++] = '0'; text[n++] = '0'; text[n++] = '0'; text[n++] = '0';
	text[n++] = '0'; text[n++] = '0'; text[n++] = '0'; text[n++] = '0';
	text[n++] = ';';
	for (const char *s = k->desc; *s; s++)
		text[n++] = *s;
	text[n] = '\0';
	if (buflen > 0 && ulx_user_copy_out(ubuf, text, (size_t)(n + 1 <= buflen ? n + 1 : buflen)) < 0)
		return -LX_EFAULT;
	return n + 1;
}

static long keyctl_read(struct key *k, uint64_t ubuf, long buflen)
{
	if (k->is_ring) {
		long bytes = k->nlinks * 4;
		long n = bytes < buflen ? bytes : buflen;

		if (n > 0 && ulx_user_copy_out(ubuf, k->links, (size_t)n) < 0)
			return -LX_EFAULT;
		return bytes;
	}
	if (k->revoked)
		return -LX_EKEYREVOKED;
	{
		long n = k->plen < (uint32_t)buflen ? (long)k->plen : buflen;

		if (n > 0 && ulx_user_copy_out(ubuf, k->payload, (size_t)n) < 0)
			return -LX_EFAULT;
		return k->plen;
	}
}

/* search the ring and the keyrings it holds, two levels down */
static long search_ring(struct key *r, uint64_t utype, uint64_t udesc)
{
	char type[KEY_TYPE], desc[KEY_DESC];
	struct key *f;
	long n;

	if ((n = copy_name(utype, type, sizeof type)) < 0)
		return n;
	if ((n = copy_name(udesc, desc, sizeof desc)) < 0)
		return n;
	f = find_in(r, type, desc, 2);
	return f ? f->serial : -LX_ENOKEY;
}

SYS(keyctl)
{
	long op = a0;
	struct key *k;
	long err = 0;

	switch (op) {
	case KEYCTL_GET_KEYRING_ID:
		k = key_by_serial(a1);
		return k ? k->serial : -LX_ENOKEY;
	case KEYCTL_JOIN_SESSION_KEYRING:
		return keyctl_join(a1);
	case KEYCTL_UPDATE:
		k = key_by_serial(a1);
		if (!k)
			return -LX_ENOKEY;
		if (k->is_ring)
			return -LX_EOPNOTSUPP;
		if (k->revoked)
			return -LX_EKEYREVOKED;
		if (a3 > KEY_PAYLOAD)
			return -LX_EINVAL;
		if (ulx_user_copy_in(k->payload, a2, a3) < 0)
			return -LX_EFAULT;
		k->plen = (uint32_t)a3;
		return 0;
	case KEYCTL_REVOKE:
		k = key_by_serial(a1);
		if (!k)
			return -LX_ENOKEY;
		k->revoked = 1;
		return 0;
	case KEYCTL_DESCRIBE:
		k = key_by_serial(a1);
		return k ? keyctl_describe(k, a2, a3) : -LX_ENOKEY;
	case KEYCTL_CLEAR:
		k = ring_arg(a1, &err);
		if (!k)
			return err;
		k->nlinks = 0;
		return 0;
	case KEYCTL_LINK:
		k = key_by_serial(a1);
		if (!k)
			return -LX_ENOKEY;
		{
			struct key *r = ring_arg(a2, &err);

			return r ? ring_link(r, k) : err;
		}
	case KEYCTL_UNLINK:
		k = key_by_serial(a1);
		{
			struct key *r = ring_arg(a2, &err);

			if (!r)
				return err;
			for (int i = 0; i < r->nlinks; i++)
				if (k && r->links[i] == k->serial) {
					r->links[i] = r->links[--r->nlinks];
					return 0;
				}
			return -LX_ENOENT;
		}
	case KEYCTL_SEARCH:
		k = ring_arg(a1, &err);
		return k ? search_ring(k, a2, a3) : err;
	case KEYCTL_READ:
		k = key_by_serial(a1);
		return k ? keyctl_read(k, a2, a3) : -LX_ENOKEY;
	default:
		/* setperm, chown, instantiate, negate, timeouts and the
		 * requestor-keyring calls: their state is not kept */
		return -LX_EOPNOTSUPP;
	}
}

/* ---- seccomp: filters are not enforced, since dispatch is in mode.c ---- */

#define SECCOMP_SET_MODE_STRICT  0
#define SECCOMP_SET_MODE_FILTER  1
#define SECCOMP_GET_ACTION_AVAIL 2

SYS(seccomp)
{
	long op = a0, flags = a1;

	switch (op) {
	case SECCOMP_SET_MODE_STRICT:
	case SECCOMP_SET_MODE_FILTER:
		return flags ? -LX_EINVAL : -LX_ENOSYS;
	case SECCOMP_GET_ACTION_AVAIL:
		return flags ? -LX_EINVAL : -LX_EOPNOTSUPP;   /* no action is enforced */
	default:
		return -LX_EINVAL;
	}
}

/* ---- sysinfo: the uptime is real; the memory counts are not exported ---- */

struct lx_sysinfo {
	int64_t uptime;
	uint64_t loads[3];
	uint64_t totalram, freeram, sharedram, bufferram;
	uint64_t totalswap, freeswap;
	uint16_t procs;
	uint16_t pad;
	uint32_t pad2;
	uint64_t totalhigh, freehigh;
	uint32_t mem_unit;
};
_Static_assert(sizeof(struct lx_sysinfo) == 112, "struct sysinfo is 112 bytes on x86_64");

SYS(sysinfo)
{
	struct lx_sysinfo si;

	memset(&si, 0, sizeof si);
	si.uptime = (int64_t)(ulx_ticks() / 100);
	si.mem_unit = 1;
	return ulx_user_copy_out((uint64_t)a0, &si, sizeof si) < 0 ? -LX_EFAULT : 0;
}

/* membarrier: no command is supported, so the query reports none */
SYS(membarrier)
{
	long cmd = a0;

	if (cmd == 0)
		return 0;
	return -LX_EINVAL;
}

/* A restart applies only to a call that a signal interrupted, and none is
 * ever interrupted; Linux answers with -EINTR here too. */
REFUSE(restart_syscall, LX_EINTR)

/* ---- privileged calls: no capability is ever held ---- */
REFUSE(reboot, LX_EPERM)
REFUSE(sethostname, LX_EPERM)
REFUSE(setdomainname, LX_EPERM)
REFUSE(iopl, LX_EPERM)
REFUSE(ioperm, LX_EPERM)
REFUSE(acct, LX_EPERM)

/* ---- subsystems that do not exist ---- */
REFUSE(ptrace, LX_ENOSYS)
REFUSE(bpf, LX_ENOSYS)
REFUSE(perf_event_open, LX_ENOSYS)
REFUSE(kexec_load, LX_ENOSYS)
REFUSE(kexec_file_load, LX_ENOSYS)
REFUSE(create_module, LX_ENOSYS)
REFUSE(init_module, LX_ENOSYS)
REFUSE(finit_module, LX_ENOSYS)
REFUSE(delete_module, LX_ENOSYS)
REFUSE(get_kernel_syms, LX_ENOSYS)
REFUSE(query_module, LX_ENOSYS)
REFUSE(nfsservctl, LX_ENOSYS)
REFUSE(afs_syscall, LX_ENOSYS)
REFUSE(tuxcall, LX_ENOSYS)
REFUSE(vserver, LX_ENOSYS)
REFUSE(security, LX_ENOSYS)
REFUSE(_sysctl, LX_ENOSYS)
REFUSE(modify_ldt, LX_ENOSYS)
REFUSE(set_thread_area, LX_ENOSYS)
REFUSE(get_thread_area, LX_ENOSYS)
REFUSE(vhangup, LX_ENOSYS)
REFUSE(syslog, LX_ENOSYS)
REFUSE(getrusage, LX_ENOSYS)     /* no CPU time is accounted per process */
REFUSE(ioprio_set, LX_ENOSYS)
REFUSE(ioprio_get, LX_ENOSYS)
REFUSE(unshare, LX_ENOSYS)
REFUSE(setns, LX_ENOSYS)
REFUSE(kcmp, LX_ENOSYS)
REFUSE(process_vm_readv, LX_ENOSYS)
REFUSE(process_vm_writev, LX_ENOSYS)
REFUSE(process_madvise, LX_ENOSYS)
REFUSE(process_mrelease, LX_ENOSYS)
REFUSE(pidfd_open, LX_ENOSYS)
REFUSE(pidfd_getfd, LX_ENOSYS)
REFUSE(mbind, LX_ENOSYS)
REFUSE(set_mempolicy, LX_ENOSYS)
REFUSE(get_mempolicy, LX_ENOSYS)
REFUSE(migrate_pages, LX_ENOSYS)
REFUSE(move_pages, LX_ENOSYS)
REFUSE(set_mempolicy_home_node, LX_ENOSYS)
REFUSE(get_robust_list, LX_ENOSYS)
REFUSE(rseq, LX_ENOSYS)
REFUSE(rseq_slice_yield, LX_ENOSYS)
REFUSE(uprobe, LX_ENOSYS)
REFUSE(uretprobe, LX_ENOSYS)
REFUSE(listns, LX_ENOSYS)
REFUSE(lsm_get_self_attr, LX_ENOSYS)
REFUSE(lsm_set_self_attr, LX_ENOSYS)
REFUSE(lsm_list_modules, LX_ENOSYS)
REFUSE(landlock_create_ruleset, LX_ENOSYS)
REFUSE(landlock_add_rule, LX_ENOSYS)
REFUSE(landlock_restrict_self, LX_ENOSYS)
REFUSE(userfaultfd, LX_ENOSYS)
REFUSE(pkey_mprotect, LX_ENOSYS)
REFUSE(pkey_alloc, LX_ENOSYS)
REFUSE(pkey_free, LX_ENOSYS)

/* An epoll instance needs a descriptor kind in vfs.c's table, and epoll_ctl
 * and epoll_wait belong to another list; until that exists, none is made. */
REFUSE(epoll_create1, LX_ENOSYS)
