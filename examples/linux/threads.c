/*
 * threads.c - POSIX threads on the Linux compatibility mode.
 *
 * An ordinary C program built statically with musl.  Each check prints one
 * line; the last line says whether all of them passed.  Checked by make
 * check, which expects the final line and exit status 0.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define NTHREADS 4
#define ROUNDS   10000
#define BIG      (1u << 20)

static int failures;

static void check(int ok, const char *what)
{
	printf("threads: %s %s\n", what, ok ? "ok" : "FAILED");
	if (!ok)
		failures++;
}

/* ---- 1: a mutex shared by four threads ---- */

static pthread_mutex_t count_lock = PTHREAD_MUTEX_INITIALIZER;
static long counter;

static void *count_up(void *arg)
{
	for (int i = 0; i < ROUNDS; i++) {
		pthread_mutex_lock(&count_lock);
		counter++;
		pthread_mutex_unlock(&count_lock);
	}
	return arg;
}

/* ---- 2: each thread has its own pid/tid and its own memory ---- */

struct job {
	int id;
	pid_t pid;
	pid_t tid;
	unsigned char *buf;
	int file_ok;
};

static int shared_fd = -1;

/* All workers wait here once they have read their tid, so every one is
 * alive at the same time: pids are reused after a thread exits. */
static pthread_barrier_t tids_read;

static void *worker(void *p)
{
	struct job *j = p;
	struct stat st;

	j->pid = getpid();
	j->tid = (pid_t)syscall(SYS_gettid);
	pthread_barrier_wait(&tids_read);
	j->buf = malloc(BIG);            /* 1 MiB: an anonymous mapping */
	if (j->buf)
		memset(j->buf, j->id + 1, BIG);
	/* The descriptor opened by main is shared by every thread: fstat on it
	 * finds the 25-byte /hello.txt.  (Reading would move the offset that
	 * all the threads share, so the test does not read.) */
	j->file_ok = fstat(shared_fd, &st) == 0 && st.st_size == 25;
	return NULL;
}

/* ---- 3: a condition variable signalled after a sleep ---- */

static pthread_mutex_t cv_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int ready;

static void *signaller(void *p)
{
	struct timespec nap = { 0, 20 * 1000 * 1000 };

	(void)p;
	nanosleep(&nap, NULL);
	pthread_mutex_lock(&cv_lock);
	ready = 1;
	pthread_cond_signal(&cv);
	pthread_mutex_unlock(&cv_lock);
	return NULL;
}

/* ---- 4: join returns the thread's value ---- */

static void *doubler(void *p)
{
	return (void *)((uintptr_t)p * 2);
}

static long elapsed_ms(const struct timespec *from, const struct timespec *to)
{
	return (to->tv_sec - from->tv_sec) * 1000 +
	       (to->tv_nsec - from->tv_nsec) / 1000000;
}

int main(void)
{
	pthread_t th[NTHREADS];
	struct job jobs[NTHREADS];
	int nok = 0;

	/* 1 */
	for (int i = 0; i < NTHREADS; i++)
		pthread_create(&th[i], NULL, count_up, NULL);
	for (int i = 0; i < NTHREADS; i++)
		pthread_join(th[i], NULL);
	check(counter == (long)NTHREADS * ROUNDS, "mutex counter reached 40000");

	/* 2 */
	shared_fd = open("/hello.txt", O_RDONLY);
	check(shared_fd >= 0, "main opened a file on the volume");
	pthread_barrier_init(&tids_read, NULL, NTHREADS);
	for (int i = 0; i < NTHREADS; i++) {
		jobs[i].id = i;
		jobs[i].buf = NULL;
		jobs[i].file_ok = 0;
		pthread_create(&th[i], NULL, worker, &jobs[i]);
	}
	for (int i = 0; i < NTHREADS; i++)
		pthread_join(th[i], NULL);
	pthread_barrier_destroy(&tids_read);
	{
		int pids = 0, tids = 0, files = 0;

		for (int i = 0; i < NTHREADS; i++) {
			int own = jobs[i].buf != NULL;

			for (unsigned k = 0; own && k < BIG; k += 4096)
				own = jobs[i].buf[k] == (unsigned char)(i + 1);
			if (own && jobs[i].buf[BIG - 1] == (unsigned char)(i + 1))
				nok++;
			pids += jobs[i].pid == getpid();
			files += jobs[i].file_ok;
			/* distinct from main's tid and from every earlier thread's */
			int distinct = jobs[i].tid > 0 && jobs[i].tid != (pid_t)syscall(SYS_gettid);
			for (int k = 0; k < i; k++)
				distinct = distinct && jobs[k].tid != jobs[i].tid;
			tids += distinct;
		}
		check(nok == NTHREADS, "each thread's buffer kept its own bytes");
		check(pids == NTHREADS, "threads report the process pid");
		check(tids == NTHREADS, "each thread has its own tid");
		check(files == NTHREADS, "threads share the file main opened");
	}
	for (int i = 0; i < NTHREADS; i++)
		free(jobs[i].buf);
	close(shared_fd);

	/* 3 */
	pthread_create(&th[0], NULL, signaller, NULL);
	pthread_mutex_lock(&cv_lock);
	while (!ready)
		pthread_cond_wait(&cv, &cv_lock);
	pthread_mutex_unlock(&cv_lock);
	pthread_join(th[0], NULL);
	check(ready == 1, "condition variable woke the waiter");

	/* A timed wait with nobody to signal must expire, after about 50 ms. */
	{
		struct timespec before, after, due;
		int rc;

		clock_gettime(CLOCK_REALTIME, &before);
		clock_gettime(CLOCK_REALTIME, &due);
		due.tv_nsec += 50 * 1000 * 1000;
		if (due.tv_nsec >= 1000000000L) {
			due.tv_sec++;
			due.tv_nsec -= 1000000000L;
		}
		pthread_mutex_lock(&cv_lock);
		rc = pthread_cond_timedwait(&cv, &cv_lock, &due);
		pthread_mutex_unlock(&cv_lock);
		clock_gettime(CLOCK_REALTIME, &after);
		check(rc == ETIMEDOUT && elapsed_ms(&before, &after) >= 40,
		      "timed wait expired after its deadline");
	}

	/* 4 */
	pthread_create(&th[0], NULL, doubler, (void *)(uintptr_t)21);
	{
		void *ret = NULL;

		pthread_join(th[0], &ret);
		check((uintptr_t)ret == 42, "join returned the thread's value");
	}

	printf("threads: %s\n", failures ? "FAILED" : "all checks passed");
	return failures ? 1 : 0;
}
