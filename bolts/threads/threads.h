/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * threads.h - shared definitions of the threads bolt.
 *
 * The bolt extends the "linux" compatibility mode (bolts/linux) with the
 * calls that make and wait for threads.  It knows the mode only by name.
 * Each file implements one group of calls, and bolt.c registers them.
 */
#ifndef THREADS_BOLT_H
#define THREADS_BOLT_H

#include <ulx/abi.h>
#include <ulx/module.h>

#define THR_MODE "linux"

/* The word of the process's compatibility state that holds the group block.
 * The linux mode uses word 0.  Threads copy the state when they are made,
 * so every thread of a process finds the same block here. */
#define ST_GROUP 1

/* Linux errno values, returned negated. */
#define THR_EAGAIN    11
#define THR_ENOMEM    12
#define THR_EFAULT    14
#define THR_EINVAL    22
#define THR_ENOSYS    38
#define THR_ETIMEDOUT 110

/* What all the threads of one process share.  Made by the first thread of
 * the process to need it, which is the process's first thread: a thread can
 * only be made by one that has already asked for the block. */
struct thr_group {
	int tgid;                       /* the pid of the first thread */
};
struct thr_group *thr_group(void);

/* clock.c: time as the kernel counts it, in 10 ms ticks since boot */
#define NS_PER_SEC   1000000000ULL
#define NS_PER_TICK  10000000ULL
#define MAX_SECS     (1ULL << 30)   /* longer waits are clamped to this */

uint64_t thr_ns_of(const int64_t ts[2], int *ok);   /* timespec to ns */
uint64_t thr_ticks_for(uint64_t ns);               /* round up to ticks */
uint64_t thr_now_ns(void);

/* The calls.  Each takes the six system call arguments. */
#define THR_CALL(name) \
	long name(long a0 __attribute__((unused)), long a1 __attribute__((unused)), \
		  long a2 __attribute__((unused)), long a3 __attribute__((unused)), \
		  long a4 __attribute__((unused)), long a5 __attribute__((unused)))

/* thread.c */
THR_CALL(thr_clone);
THR_CALL(thr_clone3);
THR_CALL(thr_set_tid_address);
THR_CALL(thr_gettid);
THR_CALL(thr_getpid);
THR_CALL(thr_exit);
THR_CALL(thr_exit_group);
THR_CALL(thr_set_robust_list);
THR_CALL(thr_sched_yield);
THR_CALL(thr_sched_getaffinity);

/* futex.c */
THR_CALL(thr_futex);

/* clock.c */
THR_CALL(thr_clock_gettime);
THR_CALL(thr_nanosleep);

#endif /* THREADS_BOLT_H */
