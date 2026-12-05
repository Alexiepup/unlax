# Linux compatibility bolt

A bolt that declares the `linux` compatibility mode. A program built for the
Linux x86_64 ABI runs in that mode when its boot manifest entry says
`compat=linux`. The kernel itself knows nothing about Linux: it provides the
mode mechanism, the `syscall` instruction entry, per-process SSE and FS
state, and memory helpers. Everything Linux-specific is here.

## Layout

    linux.h      shared definitions and prototypes
    mode.c       the mode: registration and the dispatch table
    loader.c     the image and the start-up stack a Linux _start expects
    memory.c     brk, mmap, munmap, mprotect
    files.c      read, write, writev, ioctl (standard streams, then vfs.c)
    vfs.c        open, close, stat, lseek, getdents64, access on the LaxFS volume
    thread.c     clone, futex, sleeping, the clock, thread exit
    signal.c     rt_sigaction, rt_sigprocmask (accepted, never delivered)
    process.c    arch_prctl, uname

The Makefile compiles each file with the kernel flags and links them with
`ld -r` into one relocatable object. The module loader takes exactly one
object per bolt, so the split is invisible to the kernel.

## The ABI

The numbers, registers and `-errno` returns follow the Linux tree's
`arch/x86/entry/syscalls/syscall_64.tbl`. The calls:

| nr  | call            | behaviour here                                         |
|-----|-----------------|--------------------------------------------------------|
| 0   | read            | fd 0 gives end of file; file fds read the volume       |
| 1   | write           | fd 1 and 2 go to the console; other fds `-EBADF`       |
| 2   | open            | read-only, on the volume; see below                    |
| 3   | close           | frees the descriptor                                   |
| 4   | stat            | the volume's files; times are zero                     |
| 5   | fstat           | as `stat`, for an open file                            |
| 6   | lstat           | as `stat`: the volume stores no symbolic links         |
| 8   | lseek           | `SEEK_SET`, `SEEK_CUR`, `SEEK_END`                     |
| 9   | mmap            | anonymous mappings only, zeroed; shared by threads     |
| 10  | mprotect        | accepted; protections are not enforced                 |
| 11  | munmap          | unmaps and frees the pages                             |
| 12  | brk             | one heap, growing from `0x10000000000`; shared by threads |
| 13  | rt_sigaction    | accepted; no signal is ever delivered                  |
| 14  | rt_sigprocmask  | accepted; no signal is ever delivered                  |
| 16  | ioctl           | `-ENOTTY`: there are no terminals                      |
| 24  | sched_yield     | gives the CPU to another thread, if one is runnable    |
| 20  | writev          | as `write`, for each vector                            |
| 21  | access          | `F_OK` and `R_OK`; `W_OK` is `-EROFS`                  |
| 35  | nanosleep       | sleeps in 10 ms ticks; `rem` is never written          |
| 39  | getpid          | the process's pid, the same in every thread            |
| 56  | clone           | a thread only: `CLONE_VM` and `CLONE_THREAD` required  |
| 60  | exit            | ends this thread; the last one ends the process        |
| 63  | uname           | sysname `Linux`, machine `x86_64`                      |
| 186 | gettid          | the calling thread's pid                               |
| 202 | futex           | `WAIT`, `WAKE` and the `BITSET` forms; no requeue      |
| 204 | sched_getaffinity | one CPU                                              |
| 158 | arch_prctl      | `ARCH_SET_FS` and `ARCH_GET_FS`; FS base saved per thread |
| 217 | getdents64      | the entries of an open directory                       |
| 218 | set_tid_address | the address cleared when the thread exits; returns the pid |
| 228 | clock_gettime   | ticks since boot, 10 ms resolution, for every clock    |
| 231 | exit_group      | ends every thread of the process                       |
| 273 | set_robust_list | accepted, never used                                   |
| 257 | openat          | as `open`; `dirfd` must be `AT_FDCWD`                  |
| 262 | newfstatat      | as `stat`; `AT_EMPTY_PATH` gives `fstat`               |
| 269 | faccessat       | as `access`                                            |
| 435 | clone3          | as `clone`, with the struct's stack and TLS fields     |

Every other number returns `-ENOSYS`.

## Files

`vfs.c` serves the files of the LaxFS volume on the block device `nvme2`
(`LX_VOLUME` in that file), read-only. The volume is mounted the first time a
program opens a file. Paths are resolved from the volume's root, since a process
has no current directory, so a relative path is also taken from the root.

Each process's open files are a table of 128 entries in one kernel page. The
table belongs to the process, not to a thread: every thread sees the same
descriptors, and the page is kept in the block that brk, mmap and the
descriptors share (`lx_mm()` in `mode.c`). The page is taken on the first
open. It is not freed at exit, because a mode has no exit hook yet, so each
process that opens files leaves one page behind.

## Threads

A thread is a kernel process that shares its creator's address space. It
resumes at the instruction after `clone` with `rax` 0, on the stack and with
the TLS base the caller gave. Threads of one process share memory, the file
table and the program break; each has its own FS base, registers and exit
address. A process's address space is freed only when its last thread is
gone.

A futex waits on the pair (address space, address) with the kernel's keyed
wait. A waiter checks its word first; the kernel does not reschedule between
the check and the wait, so a wake cannot be missed. Timeouts are counted in
timer ticks, 100 per second, so they are accurate to 10 ms. The clock is the
tick count since boot: `CLOCK_REALTIME` and `CLOCK_MONOTONIC` read the same
clock, and an absolute timeout is taken on that clock.

Directory listings have no `.` or `..` entries, and they come in hash order.

## Start-up

The mode's loader maps the static ELF image, then writes `argc` (1),
`argv[0]`, an empty environment and the auxiliary vector (program headers,
page size, entry, random bytes) onto the top stack page. The start-up
`AT_RANDOM` bytes are fixed, not random.

## Tests

Five programs under `examples/linux/` run in this mode:

- `hello.c`: freestanding, makes raw Linux calls, no libc. Checked by `make check`.
- `musl-hello.c`: an ordinary C program built statically with `musl-gcc`
  (printf, malloc, uname, getpid, exit status 3). Checked by `make check`.
- `volume.c`: the same kind of program, reading `/hello.txt`, a 10000-byte file
  checked byte by byte, a seek, a directory listing and two refusals from the
  LaxFS volume. Checked by `make check`.
- `threads.c`: POSIX threads with musl. Four threads share a mutex-guarded
  counter, each allocates and fills a 1 MiB buffer, each reads the file main
  opened, a condition variable is signalled from a thread, a timed wait must
  expire after about 50 ms, and join returns a value. Checked by `make check`.
- `lua-run.c`: runs a script with the Lua 5.5 library, built statically with
  musl. Built only when `LUA_SRC` names a Lua source tree:
  `make check LUA_SRC=/path/to/lua-5.5.1`.

## Limits

- Files are read-only and come only from the LaxFS volume on `nvme2`.
- No signal is ever delivered.
- Dynamic linking is not supported: the image must be a static ET_EXEC.
- The manifest cannot pass arguments or environment, so `lua-run` has its
  script compiled in instead of running the `lua` binary with arguments.
- Protections are not enforced.
- The heap and mmap addresses are fixed by this mode, not randomized.
- Threads: no `fork` (clone without `CLONE_VM`), no requeue, no robust
  futexes, no `rseq`, and a thread cannot be stopped or signalled.
- Time has 10 ms resolution, and every clock is the time since boot.
