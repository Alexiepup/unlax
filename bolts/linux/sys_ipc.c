// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * sys_ipc.c - System V shared memory, semaphores and message queues; POSIX
 * message queues; futex wait and wake.
 *
 * The objects belong to the whole system, as in Linux.  A POSIX queue has a
 * descriptor, which is an entry of the fd table (vfs.c); the last close frees
 * it (lx_mq_free).  Shared memory can be created and sized, but it
 * cannot be attached: mapping one frame into two address spaces needs a kernel
 * call that does not exist yet.  Only futex waits block.  Nothing wakes a
 * System V or POSIX wait, so those calls return -EAGAIN or -ENOMSG instead.
 */
#include "linux.h"

#define SYS(name) \
	long lx_##name(long a0, long a1, long a2, long a3, long a4, long a5)

#define REFUSE(name, err) \
	SYS(name) \
	{ (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; \
	  return -(err); }

#ifndef LX_E2BIG
#define LX_E2BIG 7
#endif
#ifndef LX_EAGAIN
#define LX_EAGAIN 11
#endif
#ifndef LX_EACCES
#define LX_EACCES 13
#endif
#ifndef LX_EEXIST
#define LX_EEXIST 17
#endif
#ifndef LX_ENOSPC
#define LX_ENOSPC 28
#endif
#ifndef LX_ENOMSG
#define LX_ENOMSG 42
#endif
#ifndef LX_EMSGSIZE
#define LX_EMSGSIZE 90
#endif
#ifndef LX_ETIMEDOUT
#define LX_ETIMEDOUT 110
#endif

#define IPC_PRIVATE 0
#define IPC_CREAT   01000
#define IPC_EXCL    02000
#define IPC_NOWAIT  04000
#define IPC_RMID    0
#define IPC_SET     1
#define IPC_STAT    2
#define IPC_PERM_BYTES 48           /* struct ipc64_perm on x86_64 */

#define SHM_MAX_BYTES (1ULL << 20)
#define SHM_SLOTS  16
#define SEM_SLOTS  16
#define SEM_MAX    32
#define MSG_SLOTS_SYSV 16
#define MSG_BYTES  256
#define MSGQ_DEPTH 8
#define MQ_SLOTS   8
#define MQD_SLOTS  16
#define MQ_NAME_MAX 255
#define MQ_PRIO_MAX 32768

/* byte layouts of the Linux structures, filled in by hand */
static void st32(uint8_t *b, size_t off, uint32_t v) { memcpy(b + off, &v, 4); }
static void st64(uint8_t *b, size_t off, uint64_t v) { memcpy(b + off, &v, 8); }
static uint32_t ld32(const uint8_t *b, size_t off)
{
	uint32_t v;

	memcpy(&v, b + off, 4);
	return v;
}

static void put_perm(uint8_t *b, int key, uint32_t mode)
{
	st32(b, 0, (uint32_t)key);
	st32(b, 20, mode);
}

/* ---- System V shared memory: created and sized, never attached ---- */

struct shm_seg {
	int used, key, id;
	uint32_t mode;
	uint64_t size;
	int cpid;
};
static struct shm_seg shm[SHM_SLOTS];
static int shm_next_id = 1;

static struct shm_seg *shm_find(long id)
{
	for (int i = 0; i < SHM_SLOTS; i++)
		if (shm[i].used && shm[i].id == id)
			return &shm[i];
	return NULL;
}

SYS(shmget)
{
	long key = a0, size = a1, flags = a2;
	struct shm_seg *s = NULL;

	if (key != IPC_PRIVATE)
		for (int i = 0; i < SHM_SLOTS && !s; i++)
			if (shm[i].used && shm[i].key == key)
				s = &shm[i];
	if (s) {
		if ((flags & IPC_CREAT) && (flags & IPC_EXCL))
			return -LX_EEXIST;
		return (size < 0 || (uint64_t)size > s->size) ? -LX_EINVAL : s->id;
	}
	if (key != IPC_PRIVATE && !(flags & IPC_CREAT))
		return -LX_ENOENT;
	if (size <= 0 || (uint64_t)size > SHM_MAX_BYTES)
		return -LX_EINVAL;
	for (int i = 0; i < SHM_SLOTS && !s; i++)
		if (!shm[i].used)
			s = &shm[i];
	if (!s)
		return -LX_ENOSPC;
	s->used = 1;
	s->key = (int)key;
	s->id = shm_next_id++;
	s->mode = (uint32_t)flags & 0777;
	s->size = (uint64_t)size;
	s->cpid = ulx_current_pid();
	return s->id;
}

SYS(shmctl)
{
	long id = a0, cmd = a1, buf = a2;
	struct shm_seg *s = shm_find(id);
	uint8_t ds[112] = { 0 };
	uint32_t mode;

	if (!s)
		return -LX_EINVAL;
	switch (cmd) {
	case IPC_RMID:
		s->used = 0;
		return 0;
	case IPC_STAT:
		put_perm(ds, s->key, s->mode);
		st64(ds, 48, s->size);
		st32(ds, 80, (uint32_t)s->cpid);
		return ulx_user_copy_out((uint64_t)buf, ds, sizeof ds) < 0 ? -LX_EFAULT : 0;
	case IPC_SET:
		if (ulx_user_copy_in(ds, (uint64_t)buf, IPC_PERM_BYTES) < 0)
			return -LX_EFAULT;
		mode = ld32(ds, 20) & 0777;
		s->mode = mode;
		return 0;
	default:
		return -LX_ENOSYS;
	}
}

/* The segment cannot be mapped, so no attachment exists to detach. */
SYS(shmat)
{
	return -LX_ENOSYS;
}

SYS(shmdt)
{
	return -LX_EINVAL;
}

/* ---- System V semaphores ---- */

struct sem_set {
	int used, key, id;
	uint32_t mode;
	int nsems;
	uint16_t val[SEM_MAX];
	int pid[SEM_MAX];
	uint64_t otime, ctime;
};
static struct sem_set sems[SEM_SLOTS];
static int sem_next_id = 1;

static struct sem_set *sem_find(long id)
{
	for (int i = 0; i < SEM_SLOTS; i++)
		if (sems[i].used && sems[i].id == id)
			return &sems[i];
	return NULL;
}

SYS(semget)
{
	long key = a0, nsems = a1, flags = a2;
	struct sem_set *s = NULL;

	if (key != IPC_PRIVATE)
		for (int i = 0; i < SEM_SLOTS && !s; i++)
			if (sems[i].used && sems[i].key == key)
				s = &sems[i];
	if (s) {
		if ((flags & IPC_CREAT) && (flags & IPC_EXCL))
			return -LX_EEXIST;
		return (nsems > s->nsems) ? -LX_EINVAL : s->id;
	}
	if (key != IPC_PRIVATE && !(flags & IPC_CREAT))
		return -LX_ENOENT;
	if (nsems <= 0 || nsems > SEM_MAX)
		return -LX_EINVAL;
	for (int i = 0; i < SEM_SLOTS && !s; i++)
		if (!sems[i].used)
			s = &sems[i];
	if (!s)
		return -LX_ENOSPC;
	memset(s, 0, sizeof *s);
	s->used = 1;
	s->key = (int)key;
	s->id = sem_next_id++;
	s->mode = (uint32_t)flags & 0777;
	s->nsems = (int)nsems;
	return s->id;
}

SYS(semctl)
{
	long id = a0, num = a1, cmd = a2, arg = a3;
	struct sem_set *s = sem_find(id);
	uint8_t ds[104] = { 0 };

	if (!s)
		return -LX_EINVAL;
	if (cmd == IPC_RMID) {
		s->used = 0;
		return 0;
	}
	if (cmd == IPC_SET) {
		if (ulx_user_copy_in(ds, (uint64_t)arg, IPC_PERM_BYTES) < 0)
			return -LX_EFAULT;
		s->mode = ld32(ds, 20) & 0777;
		return 0;
	}
	if (cmd == IPC_STAT) {
		put_perm(ds, s->key, s->mode);
		st64(ds, 48, s->otime);
		st64(ds, 64, s->ctime);
		st64(ds, 80, (uint64_t)s->nsems);
		return ulx_user_copy_out((uint64_t)arg, ds, sizeof ds) < 0 ? -LX_EFAULT : 0;
	}
	if (cmd == 13 || cmd == 17) {          /* GETALL, SETALL: u16 per semaphore */
		uint16_t all[SEM_MAX];

		if (cmd == 13) {
			memcpy(all, s->val, sizeof all);
			return ulx_user_copy_out((uint64_t)arg, all, s->nsems * 2) < 0 ? -LX_EFAULT : 0;
		}
		if (ulx_user_copy_in(all, (uint64_t)arg, s->nsems * 2) < 0)
			return -LX_EFAULT;
		memcpy(s->val, all, sizeof all);
		return 0;
	}
	if (num < 0 || num >= s->nsems)
		return -LX_EINVAL;
	switch (cmd) {
	case 11: return s->pid[num];                          /* GETPID */
	case 12: return s->val[num];                          /* GETVAL */
	case 14: return 0;                                    /* GETNCNT: nothing waits */
	case 15: return 0;                                    /* GETZCNT: nothing waits */
	case 16:                                              /* SETVAL */
		if ((int)arg < 0 || (int)arg > 32767)
			return -LX_ERANGE;
		s->val[num] = (uint16_t)arg;
		s->pid[num] = ulx_current_pid();
		return 0;
	default:
		return -LX_EINVAL;
	}
}

#define SEM_UNDO 0x1000

/* An operation that would block returns -EAGAIN and changes nothing. */
static int sem_op_ok(uint16_t *val, int nsems, int num, int op)
{
	if (num < 0 || num >= nsems)
		return -1;
	if (op > 0)
		return 1;
	if (op == 0)
		return val[num] == 0 ? 1 : 0;
	return val[num] >= -op ? 1 : 0;
}

SYS(semtimedop)
{
	long id = a0, sops = a1, nsops = a2;
	struct sem_set *s = sem_find(id);
	uint8_t raw[SEM_MAX * 6];
	uint16_t next[SEM_MAX];
	int pids[SEM_MAX] = { 0 };

	if (!s)
		return -LX_EINVAL;
	if (nsops <= 0 || nsops > SEM_MAX)
		return -LX_E2BIG;
	if (ulx_user_copy_in(raw, (uint64_t)sops, (size_t)nsops * 6) < 0)
		return -LX_EFAULT;
	memcpy(next, s->val, sizeof next);
	for (long i = 0; i < nsops; i++) {
		uint16_t num; int16_t op, flg;

		memcpy(&num, raw + i * 6, 2);
		memcpy(&op, raw + i * 6 + 2, 2);
		memcpy(&flg, raw + i * 6 + 4, 2);
		if (flg & SEM_UNDO)
			return -LX_ENOSYS;          /* undo on exit is not tracked */
		if (sem_op_ok(next, s->nsems, num, op) < 0)
			return -LX_EINVAL;
		if (sem_op_ok(next, s->nsems, num, op) == 0)
			return -LX_EAGAIN;
		next[num] = (uint16_t)(next[num] + op);
		pids[num] = ulx_current_pid();
	}
	memcpy(s->val, next, sizeof next);
	for (int i = 0; i < s->nsems; i++)
		if (pids[i])
			s->pid[i] = pids[i];
	return 0;
}

SYS(semop)
{
	return lx_semtimedop(a0, a1, a2, 0, 0, 0);
}

/* ---- System V message queues ---- */

struct msg_slot {
	int64_t type;                   /* mtype, or the priority for POSIX */
	uint64_t seq;                   /* arrival order */
	uint32_t len, used;
	uint8_t data[MSG_BYTES];
};
_Static_assert(sizeof(struct msg_slot) * MSGQ_DEPTH <= LX_PAGE, "queue slots must fit a page");

struct msg_queue {
	int used, key, id;
	uint32_t mode;
	uint64_t qbytes, cbytes, seq, stime, rtime;
	int lspid, lrpid;
	struct msg_slot *slots;         /* one page */
};
static struct msg_queue msgq[MSG_SLOTS_SYSV];
static int msgq_next_id = 1;

static struct msg_queue *msgq_find(long id)
{
	for (int i = 0; i < MSG_SLOTS_SYSV; i++)
		if (msgq[i].used && msgq[i].id == id)
			return &msgq[i];
	return NULL;
}

SYS(msgget)
{
	long key = a0, flags = a1;
	struct msg_queue *q = NULL;

	if (key != IPC_PRIVATE)
		for (int i = 0; i < MSG_SLOTS_SYSV && !q; i++)
			if (msgq[i].used && msgq[i].key == key)
				q = &msgq[i];
	if (q) {
		if ((flags & IPC_CREAT) && (flags & IPC_EXCL))
			return -LX_EEXIST;
		return q->id;
	}
	if (key != IPC_PRIVATE && !(flags & IPC_CREAT))
		return -LX_ENOENT;
	for (int i = 0; i < MSG_SLOTS_SYSV && !q; i++)
		if (!msgq[i].used)
			q = &msgq[i];
	if (!q)
		return -LX_ENOSPC;
	if (!q->slots) {
		q->slots = ulx_alloc_pages(1);
		if (!q->slots)
			return -LX_ENOMEM;
	}
	q->used = 1;
	q->key = (int)key;
	q->id = msgq_next_id++;
	q->mode = (uint32_t)flags & 0777;
	q->qbytes = 16384;
	q->cbytes = q->seq = 0;
	return q->id;
}

static struct msg_slot *free_slot(struct msg_queue *q)
{
	for (int i = 0; i < MSGQ_DEPTH; i++)
		if (!q->slots[i].used)
			return &q->slots[i];
	return NULL;
}

SYS(msgsnd)
{
	long id = a0, uptr = a1, size = a2;
	struct msg_queue *q = msgq_find(id);
	struct msg_slot *m;
	int64_t type;

	if (!q)
		return -LX_EINVAL;
	if (size < 0 || size > MSG_BYTES)
		return -LX_EINVAL;
	if (ulx_user_copy_in(&type, (uint64_t)uptr, 8) < 0)
		return -LX_EFAULT;
	if (type < 1)
		return -LX_EINVAL;
	if (q->cbytes + (uint64_t)size > q->qbytes || !(m = free_slot(q)))
		return -LX_EAGAIN;
	if (ulx_user_copy_in(m->data, (uint64_t)uptr + 8, (size_t)size) < 0)
		return -LX_EFAULT;
	m->type = type;
	m->len = (uint32_t)size;
	m->seq = ++q->seq;
	m->used = 1;
	q->cbytes += (uint64_t)size;
	q->lspid = ulx_current_pid();
	return 0;
}

/* The message picked by msgtyp: 0 the oldest, >0 the oldest of that type,
 * <0 the oldest of the lowest type not above -msgtyp. */
static struct msg_slot *pick(struct msg_queue *q, long msgtyp, int except)
{
	struct msg_slot *best = NULL;

	for (int i = 0; i < MSGQ_DEPTH; i++) {
		struct msg_slot *m = &q->slots[i];
		int want;

		if (!m->used)
			continue;
		if (msgtyp == 0)
			want = 1;
		else if (msgtyp > 0)
			want = except ? m->type != msgtyp : m->type == msgtyp;
		else
			want = m->type <= -msgtyp;
		if (!want)
			continue;
		if (!best || (msgtyp < 0 ? m->type < best->type || (m->type == best->type && m->seq < best->seq)
					 : m->seq < best->seq))
			best = m;
	}
	return best;
}

#define MSG_NOERROR 010000
#define MSG_EXCEPT  020000

SYS(msgrcv)
{
	long id = a0, uptr = a1, size = a2, msgtyp = a3, flags = a4;
	struct msg_queue *q = msgq_find(id);
	struct msg_slot *m;
	uint32_t n;

	if (!q || size < 0)
		return -LX_EINVAL;
	m = pick(q, msgtyp, (int)(flags & MSG_EXCEPT));
	if (!m)
		return -LX_ENOMSG;            /* nothing waits to fill a queue */
	n = m->len;
	if (n > (uint64_t)size) {
		if (!(flags & MSG_NOERROR))
			return -LX_E2BIG;
		n = (uint32_t)size;
	}
	if (ulx_user_copy_out((uint64_t)uptr, &m->type, 8) < 0 ||
	    ulx_user_copy_out((uint64_t)uptr + 8, m->data, n) < 0)
		return -LX_EFAULT;
	q->cbytes -= m->len;
	m->used = 0;
	q->lrpid = ulx_current_pid();
	return (long)n;
}

SYS(msgctl)
{
	long id = a0, cmd = a1, buf = a2;
	struct msg_queue *q = msgq_find(id);
	uint8_t ds[120] = { 0 };

	if (!q)
		return -LX_EINVAL;
	switch (cmd) {
	case IPC_RMID:
		q->used = 0;
		ulx_free_pages(q->slots, 1);
		q->slots = NULL;
		return 0;
	case IPC_STAT:
		put_perm(ds, q->key, q->mode);
		st64(ds, 72, q->cbytes);
		st64(ds, 80, 0);
		st64(ds, 88, q->qbytes);
		st32(ds, 96, (uint32_t)q->lspid);
		st32(ds, 100, (uint32_t)q->lrpid);
		return ulx_user_copy_out((uint64_t)buf, ds, sizeof ds) < 0 ? -LX_EFAULT : 0;
	case IPC_SET:
		if (ulx_user_copy_in(ds, (uint64_t)buf, sizeof ds) < 0)
			return -LX_EFAULT;
		q->mode = ld32(ds, 20) & 0777;
		memcpy(&q->qbytes, ds + 88, 8);
		return 0;
	default:
		return -LX_EINVAL;
	}
}

/* ---- POSIX message queues: named, with priorities ---- */

struct mq_queue {
	int used;
	char name[MQ_NAME_MAX + 1];
	uint64_t maxmsg, msgsize;
	uint64_t seq;
	struct msg_slot *slots;         /* one page */
};
static struct mq_queue mqs[MQ_SLOTS];

struct mq_desc {
	int used, queue;
	long oflag;
};
static struct mq_desc mqd[MQD_SLOTS];

static struct mq_queue *mq_named(const char *name)
{
	for (int i = 0; i < MQ_SLOTS; i++)
		if (mqs[i].used && !strcmp(mqs[i].name, name))
			return &mqs[i];
	return NULL;
}

/* The queue descriptor an fd names, or NULL. */
static struct mq_desc *mq_desc_of(long fd)
{
	struct lx_file *f = lx_fd_get_kind(fd, LXK_MQ);

	return f ? &mqd[f->ref] : NULL;
}

/* A descriptor for d; if the table is full, the slot is freed again. */
static long mq_fd(struct mq_desc *d, long oflag)
{
	long fd = lx_fd_add(LXK_MQ, (uint64_t)(d - mqd), (oflag & 02000000) != 0);

	if (fd < 0)
		d->used = 0;
	return fd;
}

/* Poll bits of a queue: readable if any message is queued, writable if any
 * slot is free. */
int lx_mq_poll(uint64_t slot)
{
	const struct mq_queue *q = &mqs[mqd[slot].queue];
	int m = 0;

	for (int i = 0; i < MSGQ_DEPTH; i++)
		m |= q->slots[i].used ? LX_POLLIN : LX_POLLOUT;
	return m;
}

void lx_mq_free(uint64_t slot)
{
	mqd[slot].used = 0;
	lx_wake_events();
}

/* A name is "/" then one or more characters, with no other slash. */
static long mq_name_copy(long uname, char *buf)
{
	long n = 0;

	for (;;) {
		uint8_t c;

		if (n > MQ_NAME_MAX)
			return -LX_ENAMETOOLONG;
		if (ulx_user_copy_in(&c, (uint64_t)uname + n, 1) < 0)
			return -LX_EFAULT;
		buf[n] = (char)c;
		if (!c)
			break;
		n++;
	}
	if (buf[0] != '/' || n < 2)
		return -LX_EINVAL;
	for (long i = 1; i < n; i++)
		if (buf[i] == '/')
			return -LX_EINVAL;
	return n;
}

SYS(mq_open)
{
	long uname = a0, oflag = a1, uattr = a3;
	char name[MQ_NAME_MAX + 1];
	struct mq_queue *q;
	struct mq_desc *d = NULL;
	long rc;

	if ((rc = mq_name_copy(uname, name)) < 0)
		return rc;
	q = mq_named(name);
	if (q && (oflag & 0100) && (oflag & 0200))
		return -LX_EEXIST;
	if (!q) {
		int64_t attr[2] = { MSGQ_DEPTH, MSG_BYTES };   /* defaults, the most kept */

		if (!(oflag & 0100))
			return -LX_ENOENT;
		if (uattr && ulx_user_copy_in(attr, (uint64_t)uattr + 8, 16) < 0)
			return -LX_EFAULT;
		if (attr[0] <= 0 || attr[1] <= 0 || attr[0] > MSGQ_DEPTH || attr[1] > MSG_BYTES)
			return -LX_EINVAL;
		for (int i = 0; i < MQ_SLOTS && !q; i++)
			if (!mqs[i].used)
				q = &mqs[i];
		if (!q)
			return -LX_ENOSPC;
		if (!q->slots && !(q->slots = ulx_alloc_pages(1)))
			return -LX_ENOMEM;
		memcpy(q->name, name, sizeof q->name);
		q->maxmsg = (uint64_t)attr[0];
		q->msgsize = (uint64_t)attr[1];
		q->used = 1;
	}
	for (int i = 0; i < MQD_SLOTS && !d; i++)
		if (!mqd[i].used)
			d = &mqd[i];
	if (!d)
		return -LX_EMFILE;
	d->used = 1;
	d->queue = (int)(q - mqs);
	d->oflag = oflag;
	return mq_fd(d, oflag);
}

SYS(mq_unlink)
{
	char name[MQ_NAME_MAX + 1];
	struct mq_queue *q;
	long rc;

	if ((rc = mq_name_copy(a0, name)) < 0)
		return rc;
	q = mq_named(name);
	if (!q)
		return -LX_ENOENT;
	q->used = 0;
	return 0;
}

static struct msg_slot *mq_pick(struct mq_queue *q)
{
	struct msg_slot *best = NULL;

	for (int i = 0; i < MSGQ_DEPTH; i++) {
		struct msg_slot *m = &q->slots[i];

		if (!m->used)
			continue;
		if (!best || m->type > best->type || (m->type == best->type && m->seq < best->seq))
			best = m;
	}
	return best;
}

SYS(mq_timedsend)
{
	struct mq_desc *d = mq_desc_of(a0);
	uint64_t len = (uint64_t)a2;
	int64_t prio = a3;
	struct mq_queue *q;
	struct msg_slot *m = NULL;

	if (!d)
		return -LX_EBADF;
	if ((d->oflag & 3) == 0)        /* O_RDONLY */
		return -LX_EBADF;
	q = &mqs[d->queue];
	if (prio < 0 || prio >= MQ_PRIO_MAX)
		return -LX_EINVAL;
	if (len > q->msgsize)
		return -LX_EMSGSIZE;
	for (int i = 0; i < MSGQ_DEPTH && !m; i++)
		if (!q->slots[i].used)
			m = &q->slots[i];
	if (!m)
		return -LX_EAGAIN;
	if (ulx_user_copy_in(m->data, (uint64_t)a1, (size_t)len) < 0)
		return -LX_EFAULT;
	m->type = prio;
	m->len = (uint32_t)len;
	m->seq = ++q->seq;
	m->used = 1;
	lx_wake_events();
	return 0;
}

SYS(mq_timedreceive)
{
	struct mq_desc *d = mq_desc_of(a0);
	struct mq_queue *q;
	struct msg_slot *m;

	if (!d)
		return -LX_EBADF;
	if ((d->oflag & 3) == 1)        /* O_WRONLY */
		return -LX_EBADF;
	q = &mqs[d->queue];
	if (a2 < (long)q->msgsize)
		return -LX_EMSGSIZE;
	m = mq_pick(q);
	if (!m)
		return -LX_EAGAIN;
	if (ulx_user_copy_out((uint64_t)a1, m->data, m->len) < 0)
		return -LX_EFAULT;
	if (a3 && ulx_user_copy_out((uint64_t)a3, &m->type, 8) < 0)
		return -LX_EFAULT;
	m->used = 0;
	lx_wake_events();
	return m->len;
}

/* Notifications are delivered by signal or thread, and neither exists. */
SYS(mq_notify)
{
	return -LX_ENOSYS;
}

SYS(mq_getsetattr)
{
	struct mq_desc *d = mq_desc_of(a0);
	struct mq_queue *q;
	int64_t attr[8] = { 0 };
	int64_t next[8];

	if (!d)
		return -LX_EBADF;
	q = &mqs[d->queue];
	attr[0] = (d->oflag & 04000) ? 04000 : 0;
	attr[1] = (int64_t)q->maxmsg;
	attr[2] = (int64_t)q->msgsize;
	for (int i = 0; i < MSGQ_DEPTH; i++)
		attr[3] += q->slots[i].used;
	if (a2 && ulx_user_copy_in(next, (uint64_t)a2, 64) < 0)
		return -LX_EFAULT;
	if (a2) {
		if (next[0] & 04000)
			d->oflag |= 04000;
		else
			d->oflag &= ~04000L;
	}
	if (a1 && ulx_user_copy_out((uint64_t)a1, attr, 64) < 0)
		return -LX_EFAULT;
	return 0;
}

/* ---- futex wait and wake, on 32-bit words ---- */

#define FUTEX2_SIZE_U32 0x02
#define FUTEX2_NUMA     0x04
#define CLOCK_MONOTONIC 1
#define FUTEX_BITSET_ALL 0xffffffffu
#define TICK_NS 10000000ULL

static int futex_flags_ok(long flags)
{
	return (flags & 0x03) == FUTEX2_SIZE_U32 && !(flags & FUTEX2_NUMA);
}

SYS(futex_wake)
{
	uint64_t uaddr = (uint64_t)a0;
	uint32_t mask = (uint32_t)a1;
	long nr = a2, flags = a3;

	if (!futex_flags_ok(flags) || nr < 0)
		return -LX_EINVAL;
	if (mask != FUTEX_BITSET_ALL)
		return -LX_ENOSYS;           /* only the match-all mask is kept */
	return ulx_proc_wake(uaddr, (int)nr);
}

/* The word is checked, and then the caller waits on its address.  The
 * timeout is absolute, on the monotonic clock. */
SYS(futex_wait)
{
	uint64_t uaddr = (uint64_t)a0;
	uint32_t val = (uint32_t)a1, word;
	uint32_t mask = (uint32_t)a2;
	long flags = a3, uts = a4, clockid = a5;
	struct { int64_t sec, nsec; } ts;
	uint64_t deadline = 0, now;

	if (!futex_flags_ok(flags))
		return -LX_EINVAL;
	if (mask != FUTEX_BITSET_ALL)
		return -LX_ENOSYS;
	if (ulx_user_copy_in(&word, uaddr, 4) < 0)
		return -LX_EFAULT;
	if (word != val)
		return -LX_EAGAIN;
	if (uts) {
		if (clockid != CLOCK_MONOTONIC)
			return -LX_ENOSYS;
		if (ulx_user_copy_in(&ts, (uint64_t)uts, sizeof ts) < 0)
			return -LX_EFAULT;
		if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
			return -LX_EINVAL;
		deadline = (uint64_t)ts.sec * 100 + ((uint64_t)ts.nsec + TICK_NS - 1) / TICK_NS;
		now = ulx_ticks();
		if (deadline <= now)
			return -LX_ETIMEDOUT;
	}
	return ulx_proc_wait(uaddr, deadline) ? 0 : -LX_ETIMEDOUT;
}

REFUSE(futex_waitv, LX_ENOSYS)        /* a list of words is not kept */
REFUSE(futex_requeue, LX_ENOSYS)      /* waiters cannot move between keys */
