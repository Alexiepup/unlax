// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * sys_net.c - AF_UNIX stream and datagram sockets, in kernel memory.
 *
 * Each socket object is one slot of a table shared by the whole system.  A
 * descriptor names its slot through the fd table (vfs.c), and the last close
 * frees the slot (lx_sock_free).  Each socket has one page of receive buffer,
 * kept when its slot is reused.  No call blocks: a send to a full buffer or a
 * receive from an empty one returns -EAGAIN.  Internet families need a network
 * driver and a TCP/IP stack, which do not exist, so they get -EAFNOSUPPORT.
 */
#include "linux.h"

#define SYS(name) \
	long lx_##name(long a0, long a1, long a2, long a3, long a4, long a5)

#ifndef LX_ENOTSOCK
#define LX_ENOTSOCK 88
#endif
#ifndef LX_EDESTADDRREQ
#define LX_EDESTADDRREQ 89
#endif
#ifndef LX_EMSGSIZE
#define LX_EMSGSIZE 90
#endif
#ifndef LX_EPROTONOSUPPORT
#define LX_EPROTONOSUPPORT 93
#endif
#ifndef LX_ESOCKTNOSUPPORT
#define LX_ESOCKTNOSUPPORT 94
#endif
#ifndef LX_EOPNOTSUPP
#define LX_EOPNOTSUPP 95
#endif
#ifndef LX_EAFNOSUPPORT
#define LX_EAFNOSUPPORT 97
#endif
#ifndef LX_EADDRINUSE
#define LX_EADDRINUSE 98
#endif
#ifndef LX_ENOPROTOOPT
#define LX_ENOPROTOOPT 92
#endif
#ifndef LX_EISCONN
#define LX_EISCONN 106
#endif
#ifndef LX_ENOTCONN
#define LX_ENOTCONN 107
#endif
#ifndef LX_ECONNREFUSED
#define LX_ECONNREFUSED 111
#endif
#ifndef LX_EPIPE
#define LX_EPIPE 32
#endif
#ifndef LX_EAGAIN
#define LX_EAGAIN 11
#endif

#define AF_UNIX      1
#define SOCK_STREAM  1
#define SOCK_DGRAM   2
#define SOCK_TYPE_MASK 0xf
#define SOCK_NONBLOCK 04000
#define SOCK_CLOEXEC  02000
#define SOL_SOCKET   1
#define SO_TYPE      3
#define SO_ERROR     4
#define SO_SNDBUF    7
#define SO_RCVBUF    8
#define SO_PROTOCOL  38
#define SO_DOMAIN    39
#define SO_ACCEPTCONN 30
#define SHUT_RD      0
#define SHUT_WR      1
#define SHUT_RDWR    2
#define MSG_OOB      0x1
#define MSG_PEEK     0x2
#define MSG_TRUNC    0x20
#define MSG_DONTWAIT 0x40
#define MSG_WAITALL  0x100
#define MSG_NOSIGNAL 0x4000
#define MSG_KNOWN (MSG_PEEK | MSG_TRUNC | MSG_DONTWAIT | MSG_WAITALL | MSG_NOSIGNAL)

#define SOCK_SLOTS   32
#define SOCK_BUF     4096
#define SOCK_BACKLOG 8
#define UN_PATH_MAX  108
#define SOCKADDR_UN_MAX (2 + UN_PATH_MAX)

enum sock_state { SS_NEW, SS_BOUND, SS_LISTEN, SS_CONNECTED };

struct sock {
	int used, type, state;
	int peer;                       /* slot of the connected socket, or -1 */
	uint8_t shut_rd, shut_wr;
	uint8_t namelen;                /* 0: unnamed; name is as bound */
	char name[UN_PATH_MAX];
	int backlog[SOCK_BACKLOG];      /* listener: connected sockets not yet accepted */
	int nbacklog;
	uint32_t rx_head, rx_used;      /* ring in the socket's page */
	uint8_t *rx;
};
static struct sock socks[SOCK_SLOTS];

/* A datagram in the ring is a header, then its bytes. */
struct dgram_hdr {
	uint32_t len;
	int32_t sender;                 /* slot, or -1 */
};

/* The socket a descriptor names, or NULL. */
static struct sock *sock_at(long fd)
{
	struct lx_file *f = lx_fd_get_kind(fd, LXK_SOCKET);

	if (!f || !socks[f->ref].used)
		return NULL;
	return &socks[f->ref];
}

static int slot_of(struct sock *s)
{
	return (int)(s - socks);
}

static struct sock *sock_new(int type)
{
	for (int i = 0; i < SOCK_SLOTS; i++) {
		struct sock *s = &socks[i];

		if (s->used)
			continue;
		{
			uint8_t *rx = s->rx;

			memset(s, 0, sizeof *s);
			s->rx = rx;
		}
		s->used = 1;
		s->type = type;
		s->peer = -1;
		return s;
	}
	return NULL;
}

static struct sock *name_find(const char *name, uint8_t len, int type)
{
	for (int i = 0; i < SOCK_SLOTS; i++) {
		struct sock *s = &socks[i];

		if (s->used && s->state == SS_BOUND && s->type == type &&
		    s->namelen == len && !memcmp(s->name, name, len))
			return s;
	}
	return NULL;
}

/* Copy a sockaddr_un from user memory: the family, then the name bytes. */
static long addr_in(long uaddr, long len, char *name, uint8_t *namelen)
{
	uint16_t fam;
	long n;

	if (len < 2 || len > SOCKADDR_UN_MAX)
		return -LX_EINVAL;
	if (ulx_user_copy_in(&fam, (uint64_t)uaddr, 2) < 0)
		return -LX_EFAULT;
	if (fam != AF_UNIX)
		return -LX_EAFNOSUPPORT;
	n = len - 2;
	if (n == 0)
		return -LX_EINVAL;
	if (ulx_user_copy_in(name, (uint64_t)uaddr + 2, (size_t)n) < 0)
		return -LX_EFAULT;
	*namelen = (uint8_t)n;
	return 0;
}

/* Write a sockaddr_un for name into user memory, as far as len allows. */
static long addr_out(long uaddr, long ulen, const struct sock *s)
{
	uint8_t buf[SOCKADDR_UN_MAX];
	uint32_t total = 2;
	uint16_t fam = AF_UNIX;
	uint32_t len;

	if (!uaddr)
		return 0;
	if (ulx_user_copy_in(&len, (uint64_t)ulen, 4) < 0)
		return -LX_EFAULT;
	memcpy(buf, &fam, 2);
	if (s && s->namelen) {
		memcpy(buf + 2, s->name, s->namelen);
		total += s->namelen;
	}
	if (len > total)
		len = total;
	if (ulx_user_copy_out((uint64_t)uaddr, buf, len) < 0)
		return -LX_EFAULT;
	return ulx_user_copy_out((uint64_t)ulen, &total, 4) < 0 ? -LX_EFAULT : 0;
}

static void ring_put(struct sock *s, const void *src, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		s->rx[(s->rx_head + s->rx_used + i) % SOCK_BUF] = ((const uint8_t *)src)[i];
	s->rx_used += n;
	lx_wake_events();
}

/* Copy n bytes starting off bytes into the ring; the ring is not changed. */
static void ring_read(const struct sock *s, uint32_t off, void *dst, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		((uint8_t *)dst)[i] = s->rx[(s->rx_head + off + i) % SOCK_BUF];
}

static void ring_drop(struct sock *s, uint32_t n)
{
	s->rx_head = (s->rx_head + n) % SOCK_BUF;
	s->rx_used -= n;
	lx_wake_events();
}

static long rx_ready(struct sock *s)
{
	if (!s->rx && !(s->rx = ulx_alloc_pages(1)))
		return -LX_ENOMEM;
	return 0;
}

/* Bytes move through one static buffer.  Only one call runs at a time on
 * the one CPU, and no call sleeps while it holds the buffer. */
static uint8_t xfer[SOCK_BUF];

/* Send n bytes from xfer.  A datagram is one record: all of it or none. */
static long send_buf(struct sock *s, struct sock *dst, uint32_t n)
{
	struct dgram_hdr h;
	long rc;

	if (s->type == SOCK_DGRAM) {
		if (!dst)
			return -LX_EDESTADDRREQ;
		if (n + sizeof h > SOCK_BUF)
			return -LX_EMSGSIZE;
		if ((rc = rx_ready(dst)) < 0)
			return rc;
		if (SOCK_BUF - dst->rx_used < n + sizeof h)
			return -LX_EAGAIN;
		h.len = n;
		h.sender = slot_of(s);
		ring_put(dst, &h, sizeof h);
		ring_put(dst, xfer, n);
		return n;
	}
	if (s->state != SS_CONNECTED || !dst)
		return -LX_ENOTCONN;
	if (s->shut_wr || dst->shut_rd)
		return -LX_EPIPE;
	if ((rc = rx_ready(dst)) < 0)
		return rc;
	if (SOCK_BUF - dst->rx_used == 0)
		return -LX_EAGAIN;
	if (n > SOCK_BUF - dst->rx_used)
		n = SOCK_BUF - dst->rx_used;
	ring_put(dst, xfer, n);
	return n;
}

struct recv_info {
	int sender;                     /* slot, or -1 */
	int truncated;
	uint32_t full;                  /* the datagram's whole length */
};

/* Take up to cap bytes into xfer: a datagram (the whole one, or its first
 * cap bytes), or what a stream has.  With peek the data stays queued. */
static long recv_buf(struct sock *s, uint32_t cap, int peek, struct recv_info *ri)
{
	struct dgram_hdr h;
	struct sock *peer = s->peer >= 0 ? &socks[s->peer] : NULL;
	uint32_t n;

	ri->sender = -1;
	ri->truncated = 0;
	if (s->type == SOCK_DGRAM) {
		if (!s->rx_used)
			return -LX_EAGAIN;
		ring_read(s, 0, &h, sizeof h);
		n = h.len < cap ? h.len : cap;
		ri->sender = h.sender;
		ri->full = h.len;
		ri->truncated = h.len > cap;
		ring_read(s, sizeof h, xfer, n);
		if (!peek)
			ring_drop(s, sizeof h + h.len);
		return n;
	}
	if (s->state != SS_CONNECTED)
		return -LX_ENOTCONN;
	if (!s->rx_used) {
		if (s->shut_rd || !peer || peer->shut_wr)
			return 0;               /* end of file */
		return -LX_EAGAIN;
	}
	n = s->rx_used < cap ? s->rx_used : cap;
	ring_read(s, 0, xfer, n);
	if (!peek)
		ring_drop(s, n);
	ri->full = n;
	return n;
}

/* A descriptor for socket s.  The socket(2) flags are the entry's. */
static long sock_fd(struct sock *s, long type)
{
	long fd = lx_fd_add(LXK_SOCKET, (uint64_t)slot_of(s), (type & SOCK_CLOEXEC) != 0);

	if (fd < 0) {
		s->used = 0;
		return fd;
	}
	lx_fd_get(fd)->nonblock = (type & SOCK_NONBLOCK) != 0;
	return fd;
}

/* The last descriptor of a socket is closed: its slot is free.  Its peer, if
 * the peer still is this socket's, is disconnected, so the peer reads end of
 * file and cannot send. */
void lx_sock_free(uint64_t slot)
{
	struct sock *s = &socks[slot];

	if (s->peer >= 0 && socks[s->peer].used && socks[s->peer].peer == (int)slot)
		socks[s->peer].peer = -1;
	s->used = 0;
	lx_wake_events();
}

/* The poll bits of a socket: data or a pending connection to read, and room
 * in the peer's buffer to write. */
int lx_sock_poll(uint64_t slot)
{
	struct sock *s = &socks[slot];
	struct sock *peer = s->peer >= 0 ? &socks[s->peer] : NULL;
	int m = 0;

	if (s->rx_used || s->nbacklog)
		m |= LX_POLLIN;
	if (s->type == SOCK_STREAM && s->state == SS_CONNECTED && (!peer || s->shut_rd))
		m |= LX_POLLIN | LX_POLLHUP;
	if (s->type == SOCK_DGRAM || (peer && peer->rx_used < SOCK_BUF))
		m |= LX_POLLOUT;
	return m;
}

/* ---- creating, naming and connecting ---- */

SYS(socket)
{
	long domain = a0, type = a1, proto = a2;
	struct sock *s;

	if (domain != AF_UNIX)
		return -LX_EAFNOSUPPORT;
	if ((type & SOCK_TYPE_MASK) != SOCK_STREAM && (type & SOCK_TYPE_MASK) != SOCK_DGRAM)
		return -LX_ESOCKTNOSUPPORT;
	if (type & ~(SOCK_TYPE_MASK | SOCK_NONBLOCK | SOCK_CLOEXEC))
		return -LX_EINVAL;
	if (proto != 0)
		return -LX_EPROTONOSUPPORT;
	s = sock_new(type & SOCK_TYPE_MASK);
	if (!s)
		return -LX_EMFILE;
	return sock_fd(s, type);
}

SYS(socketpair)
{
	long domain = a0, type = a1, proto = a2, uv = a3;
	struct sock *a, *b;
	int32_t fds[2];
	long fd0, fd1;

	if (domain != AF_UNIX)
		return -LX_EAFNOSUPPORT;
	if ((type & SOCK_TYPE_MASK) != SOCK_STREAM && (type & SOCK_TYPE_MASK) != SOCK_DGRAM)
		return -LX_ESOCKTNOSUPPORT;
	if (type & ~(SOCK_TYPE_MASK | SOCK_NONBLOCK | SOCK_CLOEXEC))
		return -LX_EINVAL;
	if (proto != 0)
		return -LX_EPROTONOSUPPORT;
	if (!(a = sock_new(type & SOCK_TYPE_MASK)))
		return -LX_EMFILE;
	if (!(b = sock_new(type & SOCK_TYPE_MASK))) {
		a->used = 0;
		return -LX_EMFILE;
	}
	a->peer = slot_of(b);
	b->peer = slot_of(a);
	a->state = b->state = SS_CONNECTED;
	fd0 = sock_fd(a, type);
	if (fd0 < 0) {
		b->used = 0;
		return fd0;
	}
	fd1 = sock_fd(b, type);
	if (fd1 < 0) {
		lx_close(fd0);
		return fd1;
	}
	fds[0] = (int32_t)fd0;
	fds[1] = (int32_t)fd1;
	return ulx_user_copy_out((uint64_t)uv, fds, sizeof fds) < 0 ? -LX_EFAULT : 0;
}

SYS(bind)
{
	struct sock *s = sock_at(a0);
	char name[UN_PATH_MAX];
	uint8_t len;
	long rc;

	if (!s)
		return -LX_ENOTSOCK;
	if (s->state != SS_NEW)
		return -LX_EINVAL;
	if ((rc = addr_in(a1, a2, name, &len)) < 0)
		return rc;
	if (name[0] != 0)
		return -LX_EROFS;             /* a path needs a node on the read-only volume */
	if (name_find(name, len, s->type))
		return -LX_EADDRINUSE;
	memcpy(s->name, name, len);
	s->namelen = len;
	s->state = SS_BOUND;
	return 0;
}

SYS(listen)
{
	struct sock *s = sock_at(a0);

	if (!s)
		return -LX_ENOTSOCK;
	if (s->type != SOCK_STREAM)
		return -LX_EOPNOTSUPP;
	if (s->state != SS_BOUND)
		return -LX_EINVAL;
	s->state = SS_LISTEN;
	return 0;
}

SYS(connect)
{
	struct sock *s = sock_at(a0), *t, *child;
	char name[UN_PATH_MAX];
	uint8_t len;
	long rc;

	if (!s)
		return -LX_ENOTSOCK;
	if (s->state == SS_CONNECTED)
		return -LX_EISCONN;
	if ((rc = addr_in(a1, a2, name, &len)) < 0)
		return rc;
	t = name_find(name, len, s->type);
	if (!t)
		return -LX_ECONNREFUSED;
	if (s->type == SOCK_DGRAM) {
		s->peer = slot_of(t);
		s->state = SS_CONNECTED;
		lx_wake_events();
		return 0;
	}
	if (t->state != SS_LISTEN || t->nbacklog == SOCK_BACKLOG)
		return t->state != SS_LISTEN ? -LX_ECONNREFUSED : -LX_EAGAIN;
	child = sock_new(SOCK_STREAM);
	if (!child)
		return -LX_EMFILE;
	child->state = SS_CONNECTED;
	child->peer = slot_of(s);
	memcpy(child->name, t->name, t->namelen);
	child->namelen = t->namelen;
	s->peer = slot_of(child);
	s->state = SS_CONNECTED;
	t->backlog[t->nbacklog++] = slot_of(child);
	lx_wake_events();
	return 0;
}

SYS(accept4)
{
	struct sock *l = sock_at(a0), *c;
	long flags = a3;
	int i;

	if (!l)
		return -LX_ENOTSOCK;
	if (l->state != SS_LISTEN)
		return -LX_EINVAL;
	if (flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC))
		return -LX_EINVAL;
	if (!l->nbacklog)
		return -LX_EAGAIN;
	c = &socks[l->backlog[0]];
	for (i = 1; i < l->nbacklog; i++)
		l->backlog[i - 1] = l->backlog[i];
	l->nbacklog--;
	if (addr_out(a1, a2, &socks[c->peer]) < 0)
		return -LX_EFAULT;
	return sock_fd(c, flags);
}

SYS(accept)
{
	return lx_accept4(a0, a1, a2, 0, 0, 0);
}

/* ---- sending and receiving ---- */

/* Send a user buffer.  A stream takes as much as fits; a datagram must fit. */
static long send_user(struct sock *s, struct sock *dst, uint64_t uaddr, uint64_t len)
{
	uint64_t done = 0;
	long rc;

	if (s->type == SOCK_DGRAM) {
		if (len > SOCK_BUF)
			return -LX_EMSGSIZE;
		if (ulx_user_copy_in(xfer, uaddr, len) < 0)
			return -LX_EFAULT;
		return send_buf(s, dst, (uint32_t)len);
	}
	while (done < len) {
		uint64_t n = len - done < SOCK_BUF ? len - done : SOCK_BUF;

		if (ulx_user_copy_in(xfer, uaddr + done, n) < 0)
			return done ? (long)done : -LX_EFAULT;
		rc = send_buf(s, dst, (uint32_t)n);
		if (rc < 0)
			return done ? (long)done : rc;
		done += (uint64_t)rc;
		if (rc < (long)n)
			break;
	}
	return (long)done;
}

/* Resolve the destination of a send: the address given, or the peer. */
static long dest_of(struct sock *s, uint64_t uaddr, long alen, struct sock **dst)
{
	char name[UN_PATH_MAX];
	uint8_t len;
	long rc;

	*dst = NULL;
	if (uaddr) {
		if ((rc = addr_in((long)uaddr, alen, name, &len)) < 0)
			return rc;
		*dst = name_find(name, len, s->type);
		return *dst ? 0 : -LX_ECONNREFUSED;
	}
	if (s->peer >= 0)
		*dst = &socks[s->peer];
	return 0;
}

SYS(sendto)
{
	struct sock *s = sock_at(a0), *dst;
	long rc;

	if (!s)
		return -LX_ENOTSOCK;
	if (a3 & MSG_OOB)
		return -LX_EOPNOTSUPP;
	if ((rc = dest_of(s, (uint64_t)a4, a5, &dst)) < 0)
		return rc;
	return send_user(s, dst, (uint64_t)a1, (uint64_t)a2);
}

/* Deliver a received message's sender address, or the family alone. */
static long sender_addr(long uaddr, long ulen, const struct recv_info *ri)
{
	return addr_out(uaddr, ulen, ri->sender >= 0 ? &socks[ri->sender] : NULL);
}

SYS(recvfrom)
{
	struct sock *s = sock_at(a0);
	struct recv_info ri;
	long n, rc;

	if (!s)
		return -LX_ENOTSOCK;
	if (a3 & ~(MSG_PEEK | MSG_DONTWAIT | MSG_WAITALL | MSG_TRUNC))
		return -LX_EOPNOTSUPP;
	n = recv_buf(s, a2 < SOCK_BUF ? (uint32_t)a2 : SOCK_BUF, a3 & MSG_PEEK, &ri);
	if (n < 0)
		return n;
	if (ulx_user_copy_out((uint64_t)a1, xfer, (size_t)n) < 0)
		return -LX_EFAULT;
	if (a4 && (rc = sender_addr(a4, a5, &ri)) < 0)
		return rc;
	if ((a3 & MSG_TRUNC) && ri.truncated)
		return ri.full;
	return n;
}

struct msghdr_lx {
	uint64_t name;
	uint32_t namelen;
	uint32_t pad;
	uint64_t iov;
	uint64_t iovlen;
	uint64_t control;
	uint64_t controllen;
	int32_t flags;
};

struct iovec_lx { uint64_t base, len; };

/* Gather the iovecs into xfer; returns the byte count, or -errno. */
static long gather(const struct msghdr_lx *m)
{
	uint32_t total = 0;

	if (m->iovlen > 8)
		return -LX_EINVAL;
	for (uint64_t i = 0; i < m->iovlen; i++) {
		struct iovec_lx v;
		uint32_t n;

		if (ulx_user_copy_in(&v, m->iov + i * sizeof v, sizeof v) < 0)
			return -LX_EFAULT;
		n = v.len > SOCK_BUF - total ? SOCK_BUF - total : (uint32_t)v.len;
		if (n && ulx_user_copy_in(xfer + total, v.base, n) < 0)
			return -LX_EFAULT;
		total += n;
	}
	return total;
}

/* Scatter n bytes of xfer over the iovecs. */
static long scatter(const struct msghdr_lx *m, uint32_t n)
{
	uint32_t done = 0;

	for (uint64_t i = 0; i < m->iovlen && done < n; i++) {
		struct iovec_lx v;
		uint32_t k;

		if (ulx_user_copy_in(&v, m->iov + i * sizeof v, sizeof v) < 0)
			return -LX_EFAULT;
		k = v.len > n - done ? n - done : (uint32_t)v.len;
		if (k && ulx_user_copy_out(v.base, xfer + done, k) < 0)
			return -LX_EFAULT;
		done += k;
	}
	return done;
}

SYS(sendmsg)
{
	struct sock *s = sock_at(a0), *dst;
	struct msghdr_lx m;
	long n, rc;

	if (!s)
		return -LX_ENOTSOCK;
	if (a2 & MSG_OOB)
		return -LX_EOPNOTSUPP;
	if (ulx_user_copy_in(&m, (uint64_t)a1, sizeof m) < 0)
		return -LX_EFAULT;
	if (m.controllen)
		return -LX_EOPNOTSUPP;          /* rights and credentials are not passed */
	if ((rc = dest_of(s, m.name, m.namelen, &dst)) < 0)
		return rc;
	if ((n = gather(&m)) < 0)
		return n;
	return send_buf(s, dst, (uint32_t)n);
}

SYS(recvmsg)
{
	struct sock *s = sock_at(a0);
	struct msghdr_lx m;
	struct recv_info ri;
	uint32_t zero = 0;
	long n, rc;

	if (!s)
		return -LX_ENOTSOCK;
	if (ulx_user_copy_in(&m, (uint64_t)a1, sizeof m) < 0)
		return -LX_EFAULT;
	if (a2 & ~(MSG_PEEK | MSG_DONTWAIT | MSG_WAITALL | MSG_TRUNC))
		return -LX_EOPNOTSUPP;
	n = recv_buf(s, SOCK_BUF, a2 & MSG_PEEK, &ri);
	if (n < 0)
		return n;
	if ((rc = scatter(&m, (uint32_t)n)) < 0)
		return rc;
	if (m.name && (rc = sender_addr((long)m.name, a1 + 8, &ri)) < 0)
		return rc;
	if (ulx_user_copy_out((uint64_t)a1 + 40, &zero, 4) < 0 ||   /* msg_controllen */
	    ulx_user_copy_out((uint64_t)a1 + 48, &(int32_t){ ri.truncated ? MSG_TRUNC : 0 }, 4) < 0)
		return -LX_EFAULT;
	return n;
}

SYS(shutdown)
{
	struct sock *s = sock_at(a0);

	if (!s)
		return -LX_ENOTSOCK;
	if (s->state != SS_CONNECTED)
		return -LX_ENOTCONN;
	if (a1 != SHUT_RD && a1 != SHUT_WR && a1 != SHUT_RDWR)
		return -LX_EINVAL;
	if (a1 != SHUT_WR)
		s->shut_rd = 1;
	if (a1 != SHUT_RD)
		s->shut_wr = 1;
	return 0;
}

SYS(getsockname)
{
	struct sock *s = sock_at(a0);

	if (!s)
		return -LX_ENOTSOCK;
	return addr_out(a1, a2, s);
}

SYS(getpeername)
{
	struct sock *s = sock_at(a0);

	if (!s)
		return -LX_ENOTSOCK;
	if (s->state != SS_CONNECTED)
		return -LX_ENOTCONN;
	return addr_out(a1, a2, &socks[s->peer]);
}

/* No socket option is kept, so setting one fails. */
SYS(setsockopt)
{
	return sock_at(a0) ? -LX_ENOPROTOOPT : -LX_ENOTSOCK;
}

SYS(getsockopt)
{
	struct sock *s = sock_at(a0);
	int32_t v;

	if (!s)
		return -LX_ENOTSOCK;
	if (a1 != SOL_SOCKET)
		return -LX_ENOPROTOOPT;
	switch (a2) {
	case SO_TYPE:       v = s->type; break;
	case SO_ERROR:      v = 0; break;             /* no error is ever pending */
	case SO_ACCEPTCONN: v = s->state == SS_LISTEN; break;
	case SO_DOMAIN:     v = AF_UNIX; break;
	case SO_PROTOCOL:   v = 0; break;
	case SO_SNDBUF:
	case SO_RCVBUF:     v = SOCK_BUF; break;
	default:            return -LX_ENOPROTOOPT;
	}
	return ulx_user_copy_out((uint64_t)a3, &v, 4) < 0 ? -LX_EFAULT : 0;
}

/* The multi-message calls: struct mmsghdr is a msghdr, then the byte count. */
#define MMSGHDR_BYTES 64
#define MSG_WAITFORONE 0x10000

SYS(sendmmsg)
{
	long vlen = a2, i;

	for (i = 0; i < vlen && i < 1024; i++) {
		uint64_t at = (uint64_t)a1 + (uint64_t)i * MMSGHDR_BYTES;
		long n = lx_sendmsg(a0, (long)at, a3, 0, 0, 0);
		uint32_t len;

		if (n < 0)
			return i ? i : n;
		len = (uint32_t)n;
		if (ulx_user_copy_out(at + 56, &len, 4) < 0)
			return i ? i : -LX_EFAULT;
	}
	return i;
}

/* Never blocks, so the timeout is not waited for: a short batch returns
 * what was received, and an empty queue returns -EAGAIN. */
SYS(recvmmsg)
{
	long vlen = a2, i;

	for (i = 0; i < vlen && i < 1024; i++) {
		uint64_t at = (uint64_t)a1 + (uint64_t)i * MMSGHDR_BYTES;
		long n = lx_recvmsg(a0, (long)at, a3, 0, 0, 0);
		uint32_t len;

		if (n < 0)
			return i ? i : n;
		len = (uint32_t)n;
		if (ulx_user_copy_out(at + 56, &len, 4) < 0)
			return i ? i : -LX_EFAULT;
	}
	return i;
}
