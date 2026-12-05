# Threads bolt

A bolt that gives the `linux` compatibility mode threads: clone, futexes, and
the calls that end threads and wait on the clock. It extends the mode the
`linux-compat` bolt declares, so it must load after that bolt. Its init fails,
and it does not load, if the mode is not there.

## Layout

    threads.h    shared definitions, the group block, the call prototypes
    thread.c     clone, clone3, set_tid_address, gettid, getpid, exit, exit_group,
                 set_robust_list, sched_yield, sched_getaffinity
    futex.c      futex: WAIT, WAKE and the BITSET forms
    clock.c      clock_gettime, nanosleep, and the timespec helpers
    bolt.c       the extension table and the module entry point

The Makefile compiles the files and links them with `ld -r` into one object,
as it does for the Linux bolt.

## How it works

The bolt registers each call with `ulx_compat_extend`. The kernel then calls
the bolt's handler for that number, instead of the mode's own handler, for any
process in the mode. Calls the bolt does not register are the mode's.

A thread is a kernel process that shares its creator's address space
(`ulx_proc_clone`). It resumes at the instruction after `clone` with `rax` 0,
on the stack and with the TLS base the caller gave. The memory and open files
of a process are kept in the `linux` mode's block, which the thread copies with
the rest of its state, so all threads of a process share them.

Two words of the process's compatibility state belong to this bolt. Word 0 is
the `linux` mode's. Word 1 (`ST_GROUP`) holds the group block: the pid of the
process's first thread, which `getpid` returns in every thread. A thread
copies the word when it is made, so every thread of a process finds the same
block. The block is made by the first call that needs it, and is not freed.

Each thread's clear-on-exit address is kept in a table indexed by pid, with the
group block it belongs to. The group check keeps a dead process's entry from
writing into a new process that reuses its pid. On exit the thread's address
is zeroed and waiters on it are woken, which is how `pthread_join` returns.

A futex waits on the pair (address space, address) with the kernel's keyed
wait. A waiter checks the word first; the kernel does not reschedule between
the check and the wait, so a wake cannot be missed.

Time is the kernel's tick count, 100 a second, since boot. Every clock id
reads it, with 10 ms resolution. Timeouts, including absolute ones on any
clock, are measured on it. A `nanosleep` is a keyed wait that nothing wakes.

## Calls

| nr  | call                | behaviour                                               |
|-----|---------------------|---------------------------------------------------------|
| 24  | sched_yield         | gives the CPU to another thread, if one is runnable     |
| 35  | nanosleep           | sleeps in 10 ms ticks; `rem` is never written           |
| 39  | getpid              | the process's pid, the same in every thread             |
| 56  | clone               | a thread only: `CLONE_VM` and `CLONE_THREAD` required   |
| 60  | exit                | ends this thread; the last one ends the process         |
| 186 | gettid              | the calling thread's pid                                |
| 202 | futex               | `WAIT`, `WAKE` and the `BITSET` forms; no requeue       |
| 204 | sched_getaffinity   | one CPU                                                 |
| 218 | set_tid_address     | the address cleared when the thread exits; returns the pid |
| 228 | clock_gettime       | ticks since boot, 10 ms resolution, for every clock     |
| 231 | exit_group          | ends every thread of the process                        |
| 273 | set_robust_list     | accepted, never used                                    |
| 435 | clone3              | as `clone`, with the struct's stack and TLS fields      |

Clone flags accepted: `CLONE_VM`, `CLONE_THREAD`, `CLONE_SETTLS`,
`CLONE_PARENT_SETTID`, `CLONE_CHILD_SETTID`, `CLONE_CHILD_CLEARTID`. Other
flags are ignored. `CLONE_PIDFD` is refused.

## Tests

`examples/linux/threads.c` is a musl program that runs under the `linux` mode
with this bolt loaded. Four threads share a mutex-guarded counter, each fills
a 1 MiB buffer, each fstat's the file main opened, a condition variable is
signalled from a thread, a timed wait must expire after about 50 ms, and join
returns a value. `make check` expects every line to pass.

## Limits

- No fork: a clone without `CLONE_VM` and `CLONE_THREAD` returns `-ENOSYS`.
- No requeue, no robust futexes, no `rseq`.
- A thread cannot be stopped or signalled, and no signal is delivered.
- Time has 10 ms resolution, and every clock is the time since boot.
- Each process that uses threads leaves one group page behind when it exits:
  a mode has no exit hook yet.
- The threads bolt cannot be unloaded while any `linux` process runs, because
  its extensions are in use by those processes.
