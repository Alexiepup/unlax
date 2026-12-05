/*
 * fds.c - descriptor kinds: pipes, dup, eventfd, timerfd, epoll, socket and
 * message queue descriptors, and the calls that route by kind.  Built with
 * musl and checked by `make check`.
 */
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static int fails;

#define CHECK(cond, msg) do { \
	if (cond) printf("fds: %s ok\n", msg); \
	else { printf("fds: %s FAILED (errno %d)\n", msg, errno); fails++; } \
} while (0)

static void nap_ms(long ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

	nanosleep(&ts, NULL);
}

/* ---- a writer thread that writes after a delay, to make a wait real ---- */

struct later {
	int fd;
	long ms;
	const void *buf;
	size_t len;
};

static void *write_later(void *arg)
{
	struct later *l = arg;

	nap_ms(l->ms);
	write(l->fd, l->buf, l->len);
	return NULL;
}

static void test_pipes(void)
{
	int p[2], q[2], rc;
	char buf[32];
	struct stat st;
	pthread_t th;
	struct later l;

	rc = pipe(p);
	CHECK(rc == 0 && write(p[1], "hello", 5) == 5 && read(p[0], buf, 5) == 5 &&
	      memcmp(buf, "hello", 5) == 0, "pipe carries bytes");

	CHECK(fstat(p[0], &st) == 0 && S_ISFIFO(st.st_mode), "fstat: a pipe is a FIFO");
	CHECK(lseek(p[0], 0, SEEK_SET) == -1 && errno == ESPIPE, "lseek on a pipe: ESPIPE");

	/* a blocking read waits for a writer on another thread */
	l.fd = p[1];
	l.ms = 20;
	l.buf = "later";
	l.len = 5;
	pthread_create(&th, NULL, write_later, &l);
	rc = read(p[0], buf, sizeof buf);
	pthread_join(th, NULL);
	CHECK(rc == 5 && memcmp(buf, "later", 5) == 0, "blocking read waits for data");

	close(p[1]);
	CHECK(read(p[0], buf, sizeof buf) == 0, "read after the last writer closes: end of file");
	close(p[0]);

	rc = pipe(q);
	close(q[0]);
	errno = 0;
	CHECK(write(q[1], "x", 1) == -1 && errno == EPIPE, "write with no reader: EPIPE");
	close(q[1]);

	rc = pipe(q);
	CHECK(rc == 0, "pipe: second pair");
	close(q[1]);
	close(q[0]);
}

static void test_nonblock_and_flags(void)
{
	int p[2], fd;
	char c;

	CHECK(pipe2(p, O_NONBLOCK | O_CLOEXEC) == 0, "pipe2 with flags");
	CHECK((fcntl(p[0], F_GETFL) & O_NONBLOCK) != 0, "F_GETFL reports O_NONBLOCK");
	CHECK(fcntl(p[0], F_GETFD) == FD_CLOEXEC, "F_GETFD reports FD_CLOEXEC");
	errno = 0;
	CHECK(read(p[0], &c, 1) == -1 && errno == EAGAIN, "nonblocking empty pipe: EAGAIN");
	close(p[0]);
	close(p[1]);

	CHECK(pipe(p) == 0, "pipe for dup tests");
	fd = dup(p[1]);
	CHECK(fd >= 0 && write(fd, "d", 1) == 1 && read(p[0], &c, 1) == 1 && c == 'd',
	      "dup shares the pipe");
	CHECK(dup2(p[1], 9) == 9 && write(9, "e", 1) == 1 && read(p[0], &c, 1) == 1 && c == 'e',
	      "dup2 to a chosen descriptor");
	CHECK(dup3(p[1], 10, O_CLOEXEC) == 10 && fcntl(10, F_GETFD) == FD_CLOEXEC,
	      "dup3 sets close-on-exec");
	errno = 0;
	CHECK(dup2(99, 11) == -1 && errno == EBADF, "dup2 of a closed descriptor: EBADF");

	/* redirect standard output into the pipe, then restore it */
	{
		int saved = dup(1);
		char buf[8];

		dup2(p[1], 1);
		write(1, "redir", 5);
		dup2(saved, 1);
		CHECK(read(p[0], buf, 5) == 5 && memcmp(buf, "redir", 5) == 0,
		      "dup2 onto stdout redirects the console");
		close(saved);
	}
	close(fd);
	close(9);
	close(10);
	close(p[0]);
	close(p[1]);
}

static void test_eventfd(void)
{
	int efd, sfd;
	uint64_t v = 0;

	efd = eventfd(5, 0);
	CHECK(efd >= 0 && write(efd, &(uint64_t){3}, 8) == 8, "eventfd accepts a write");
	CHECK(read(efd, &v, 8) == 8 && v == 8, "eventfd read returns the counter");
	close(efd);

	sfd = eventfd(3, EFD_SEMAPHORE | EFD_NONBLOCK);
	CHECK(sfd >= 0 && read(sfd, &v, 8) == 8 && v == 1 && read(sfd, &v, 8) == 8 && v == 1,
	      "semaphore eventfd returns 1 per read");
	close(sfd);

	efd = syscall(SYS_eventfd2, 0, EFD_NONBLOCK);
	errno = 0;
	CHECK(efd >= 0 && read(efd, &v, 8) == -1 && errno == EAGAIN,
	      "nonblocking eventfd with no count: EAGAIN");
	close(efd);
}

static void test_timerfd(void)
{
	int tfd = timerfd_create(CLOCK_MONOTONIC, 0);
	struct itimerspec its = { { 0, 0 }, { 0, 20000000 } }, cur;
	uint64_t n = 0;

	CHECK(tfd >= 0, "timerfd_create");
	CHECK(timerfd_settime(tfd, 0, &its, NULL) == 0, "timerfd_settime arms it");
	CHECK(read(tfd, &n, 8) == 8 && n >= 1, "timerfd read waits for expiration");
	CHECK(timerfd_gettime(tfd, &cur) == 0 && cur.it_value.tv_sec == 0 &&
	      cur.it_value.tv_nsec == 0, "timerfd_gettime: one shot has no time left");
	close(tfd);

	tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
	errno = 0;
	CHECK(read(tfd, &n, 8) == -1 && errno == EAGAIN, "disarmed nonblocking timerfd: EAGAIN");
	close(tfd);
}

static void test_epoll(void)
{
	int p[2], ep, rc;
	struct epoll_event ev = { EPOLLIN, { .u64 = 77 } }, out[4];
	struct later l;
	pthread_t th;

	pipe(p);
	ep = epoll_create1(EPOLL_CLOEXEC);
	CHECK(ep >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev) == 0, "epoll_ctl adds a pipe");
	CHECK(epoll_wait(ep, out, 4, 0) == 0, "epoll_wait with nothing ready: 0");

	write(p[1], "z", 1);
	rc = epoll_wait(ep, out, 4, 0);
	CHECK(rc == 1 && (out[0].events & EPOLLIN) && out[0].data.u64 == 77,
	      "epoll_wait reports the ready pipe with its data");
	read(p[0], out, 1);

	l.fd = p[1];
	l.ms = 20;
	l.buf = "w";
	l.len = 1;
	pthread_create(&th, NULL, write_later, &l);
	rc = epoll_wait(ep, out, 4, 2000);
	pthread_join(th, NULL);
	CHECK(rc == 1 && out[0].data.u64 == 77, "epoll_wait wakes when a writer arrives");
	read(p[0], out, 1);

	CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, p[0], NULL) == 0, "epoll_ctl deletes the item");
	errno = 0;
	CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, p[0], NULL) == -1 && errno == ENOENT,
	      "epoll_ctl delete of a missing item: ENOENT");
	errno = 0;
	CHECK(epoll_create1(0x1234) == -1 && errno == EINVAL, "epoll_create1 bad flags: EINVAL");
	close(ep);
	close(p[0]);
	close(p[1]);
}

static void test_sockets_and_queues(void)
{
	int sv[2], mq;
	char buf[4];
	struct mq_attr attr = { 0 };

	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
	CHECK(write(sv[0], "ab", 2) == 2 && read(sv[1], buf, 2) == 2 && memcmp(buf, "ab", 2) == 0,
	      "read and write on socket descriptors");
	close(sv[0]);
	CHECK(read(sv[1], buf, 2) == 0, "socket: peer closed reads end of file");
	close(sv[1]);

	attr.mq_maxmsg = 4;
	attr.mq_msgsize = 16;
	/* the libc wrapper returns EINVAL on this image, so the raw call is made */
	mq = syscall(SYS_mq_open, "/fdtest", O_CREAT | O_RDWR, 0600, &attr);
	CHECK(mq >= 0 && fcntl(mq, F_GETFD) == 0, "mq_open gives an ordinary descriptor");
	CHECK(close(mq) == 0 && close(mq) == -1 && errno == EBADF,
	      "a closed queue descriptor is EBADF");
	syscall(SYS_mq_unlink, "/fdtest");
}

static void test_refused(void)
{
	errno = 0;
	CHECK(syscall(SYS_signalfd4, -1, NULL, 8, 0) == -1 && errno == ENOSYS,
	      "signalfd is refused: ENOSYS");
}

int main(void)
{
	test_pipes();
	test_nonblock_and_flags();
	test_eventfd();
	test_timerfd();
	test_epoll();
	test_sockets_and_queues();
	test_refused();
	if (fails) {
		printf("fds: %d checks failed\n", fails);
		return 1;
	}
	printf("fds: all checks passed\n");
	return 0;
}
