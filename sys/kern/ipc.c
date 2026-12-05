// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ipc.c - messages between processes, and the service name registry.
 *
 * A message is a copy of at most IPC_MSG_MAX bytes, queued in the
 * receiver.  Sending never blocks: if the receiver's queue is full the
 * send fails with ULX_EBUSY, and the sender decides what to do.  Receiving
 * blocks until a message arrives.
 *
 * A service is a name bound to a pid (for example "uart").  Drivers
 * register their service at start-up; other programs look it up.  When
 * the owner exits, its names stop resolving.
 */
#include <ulx/kernel.h>
#include "kern.h"

#define SVC_MAX 16

struct service {
	char name[SVC_NAME_MAX];
	int  pid;
};

static struct service services[SVC_MAX];

int ipc_send(int dst_pid, const void *buf, size_t len)
{
	struct proc *dst = proc_by_pid(dst_pid);
	struct ipc_msg *m;

	if (!dst || dst->state == PROC_ZOMBIE)
		return ULX_ENOENT;
	if (len > IPC_MSG_MAX)
		return ULX_EINVAL;
	if (dst->q_count == IPC_QUEUE_LEN)
		return ULX_EBUSY;

	m = &dst->queue[(dst->q_head + dst->q_count) % IPC_QUEUE_LEN];
	m->src = cur_proc->pid;
	m->len = (uint16_t)len;
	memcpy(m->data, buf, len);
	dst->q_count++;

	if (dst->state == PROC_BLOCKED && dst->why == BLOCK_IPC_RECV)
		proc_wake(dst);
	return 0;
}

/* Blocks until a message is queued.  Copies up to maxlen bytes into buf.
 * Returns the number of bytes delivered and sets *src_pid. */
long ipc_recv(void *buf, size_t maxlen, int *src_pid)
{
	struct proc *self = cur_proc;
	struct ipc_msg *m;
	size_t n;

	while (self->q_count == 0)
		proc_block(BLOCK_IPC_RECV);

	m = &self->queue[self->q_head];
	n = m->len < maxlen ? m->len : maxlen;
	memcpy(buf, m->data, n);
	if (src_pid)
		*src_pid = m->src;

	self->q_head = (self->q_head + 1) % IPC_QUEUE_LEN;
	self->q_count--;
	return (long)n;
}

static struct service *find_service(const char *name)
{
	for (int i = 0; i < SVC_MAX; i++)
		if (services[i].pid && !strcmp(services[i].name, name))
			return &services[i];
	return NULL;
}

int svc_register(const char *name)
{
	struct service *s;

	if (!name[0] || strlen(name) >= SVC_NAME_MAX)
		return ULX_EINVAL;
	if (find_service(name))
		return ULX_EBUSY;
	for (int i = 0; i < SVC_MAX; i++) {
		if (services[i].pid == 0) {
			s = &services[i];
			strncpy(s->name, name, SVC_NAME_MAX - 1);
			s->pid = cur_proc->pid;
			return 0;
		}
	}
	return ULX_ENOMEM;
}

/* A dead process's names stop resolving. */
void svc_drop_pid(int pid)
{
	for (int i = 0; i < SVC_MAX; i++)
		if (services[i].pid == pid)
			services[i].pid = 0;
}

int svc_lookup(const char *name)
{
	struct service *s = find_service(name);
	struct proc *p;

	if (!s)
		return ULX_ENOENT;
	p = proc_by_pid(s->pid);
	if (!p || p->state == PROC_ZOMBIE)
		return ULX_ENOENT;
	return s->pid;
}
