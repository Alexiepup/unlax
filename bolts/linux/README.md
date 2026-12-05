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
    memory.c     brk, mmap (anonymous and file), munmap, mprotect, madvise
    files.c      read, write, writev, ioctl (standard streams, then vfs.c)
    vfs.c        open, read, pread64, stat, lseek, getdents64, access, fcntl,
                 readlink, getcwd on the LaxFS volume; the refusals for writes
    signal.c     rt_sigaction, rt_sigprocmask (accepted, never delivered)
    process.c    arch_prctl, uname, prctl, prlimit64, getrandom

The Makefile compiles each file with the kernel flags and links them with
`ld -r` into one relocatable object. The module loader takes exactly one
object per bolt, so the split is invisible to the kernel.

## The ABI

The numbers, registers and `-errno` returns follow the Linux tree's
`arch/x86/entry/syscalls/syscall_64.tbl`. The calls:

| nr  | call            | behaviour here                                         |
|-----|-----------------|--------------------------------------------------------|
| 0   | read            | fd 0 gives end of file; file fds read the volume       |
| 1   | write           | the console for fd 1 and 2; a pipe, eventfd or socket by kind; files `-EBADF` |
| 2   | open            | read-only, on the volume; see below                    |
| 3   | close           | frees the descriptor                                   |
| 4   | stat            | the volume's files; times are zero                     |
| 5   | fstat           | as `stat`, for an open file                            |
| 6   | lstat           | as `stat`: the volume stores no symbolic links         |
| 8   | lseek           | `SEEK_SET`, `SEEK_CUR`, `SEEK_END`                     |
| 9   | mmap            | anonymous mappings, zeroed; a file is copied in (private) |
| 10  | mprotect        | accepted; protections are not enforced                 |
| 11  | munmap          | unmaps and frees the pages                             |
| 12  | brk             | one heap, growing from `0x10000000000`                 |
| 13  | rt_sigaction    | accepted; no signal is ever delivered                  |
| 14  | rt_sigprocmask  | accepted; no signal is ever delivered                  |
| 16  | ioctl           | `-ENOTTY`: there are no terminals                      |
| 17  | pread64         | as `read` at an offset; the file offset does not move  |
| 20  | writev          | as `write`, for each vector                            |
| 21  | access          | `F_OK` and `R_OK`; `W_OK` is `-EROFS`                  |
| 28  | madvise         | accepted; no effect                                    |
| 72  | fcntl           | descriptor and status flags accepted; files are read-only |
| 73  | flock           | accepted for an open descriptor; nothing is locked     |
| 77  | ftruncate       | `-EINVAL`: not open for writing                        |
| 79  | getcwd          | always `/`: there is no `chdir`                        |
| 83  | mkdir           | `-EROFS`                                               |
| 87  | unlink          | `-EROFS`                                               |
| 89  | readlink        | `-EINVAL` for a path that exists: the volume has no links |
| 102 | getuid, getgid, geteuid, getegid | 0: the mode runs as root         |
| 141 | setpriority     | accepted; scheduling is unchanged                      |
| 144 | sched_setscheduler | accepted; scheduling is unchanged                   |
| 157 | prctl           | `PR_SET_NAME`, `PR_SET_DUMPABLE`, `PR_SET_NO_NEW_PRIVS`; others `-EINVAL` |
| 203 | sched_setaffinity | accepted; there is one CPU                           |
| 285 | fallocate       | `-EBADF`: not open for writing                         |
| 302 | prlimit64       | fixed limits (stack 8 MiB, 131 descriptors); a new limit is ignored |
| 318 | getrandom       | bytes from the kernel's generator (`sys/kern/random.c`) |
| 57  | fork            | a copy of the process (memory, mode state); child returns 0 |
| 58  | vfork           | as fork: the parent is not suspended, and the child's writes are not shared |
| 59  | execve          | the program is read from the volume; argv and envp are passed; the descriptors stay open |
| 322 | execveat        | as execve for `AT_FDCWD` or an absolute path; `AT_EMPTY_PATH` and other directories `-ENOSYS` |
| 61  | wait4           | sleeps until a child exits; `WNOHANG`; `-ECHILD` when none is left; pid 0 or below -1 `-EINVAL` |
| 247 | waitid          | as wait4, for exited children (`WEXITED`); process groups and pidfds `-EINVAL` |
| 39  | getpid          | the process's pid                                      |
| 60  | exit            | ends the process                                       |
| 63  | uname           | sysname `Linux`, machine `x86_64`                      |
| 158 | arch_prctl      | `ARCH_SET_FS` and `ARCH_GET_FS`; FS base saved per thread |
| 217 | getdents64      | the entries of an open directory                       |
| 218 | set_tid_address | returns the pid                                        |
| 231 | exit_group      | ends the process                                       |
| 257 | openat          | as `open`; a relative path is taken from `dirfd` (a directory opened earlier) or from `AT_FDCWD` |
| 262 | newfstatat      | as `stat`; `AT_EMPTY_PATH` gives `fstat`               |
| 269 | faccessat       | as `access`                                            |

Every other number returns `-ENOSYS`.

## Files

`vfs.c` serves the files of the LaxFS volume on the block device `nvme2`
(`LX_VOLUME` in `linux.h`), read-only. The volume is mounted the first time a
program opens a file. A process has no current directory: a path is resolved
from the volume's root, or, for a descriptor that names an open directory, from
that directory's path. Each open directory keeps its path in the fd page, in one
of eight slots of 128 bytes.

Each process's descriptors are a table of 128 entries in one kernel page, kept
in the block that brk and mmap also use (`lx_mm()` in `mode.c`); the directory
paths share that page. An entry has a kind (`enum lx_kind` in `linux.h`): a volume
file or directory, the console, a pipe end, eventfd, timerfd, epoll, socket, message
queue, and later inotify, fanotify and batch objects. Reads, writes, close, fstat,
lseek, fcntl and dup route by kind in `vfs.c`; an object is freed when no entry names
it. `pipe.c`, `eventfd.c` (eventfd and timerfd) and `epoll.c` hold the other kinds.
Blocking calls sleep on the object, or on the event key that every change wakes, and
re-check. The page is
taken on the first open and is not freed at exit, because a mode has no exit
hook yet, so each process that opens files leaves one page behind.

Calls that create or end threads, and the waits that threads use, are in the
threads bolt (`bolts/threads`), which extends this mode.

## Start-up

The mode's loader maps the ELF image (ET_EXEC), then writes `argc` (1),
`argv[0]`, an empty environment and the auxiliary vector (program headers,
page size, entry, base, platform, random bytes) onto the top stack page. The
start-up `AT_RANDOM` bytes are fixed, not random.

A program with a `PT_INTERP` segment starts in its interpreter: the bolt reads
the interpreter from the volume, places its segments at `0x7f0000000000`, and
starts it there. `AT_ENTRY` is the program's own entry point, so the
interpreter runs the program after it has loaded the libraries.

## Tests

Programs under `examples/linux/` run in this mode:

- `hello.c`: freestanding, makes raw Linux calls, no libc. Checked by `make check`.
- `musl-hello.c`: an ordinary C program built statically with `musl-gcc`
  (printf, malloc, uname, getpid, exit status 3). Checked by `make check`.
- `volume.c`: the same kind of program, reading `/hello.txt`, a 10000-byte file
  checked byte by byte, a seek, a directory listing and two refusals from the
  LaxFS volume. Checked by `make check`.
- `threads.c` (in `bolts/threads`): POSIX threads, checked by `make check`.
- `dynamic.c`: built with musl and linked dynamically; its interpreter and C
  library come from the volume. Checked by `make check`.
- `random.c`: `getrandom`, checked by `make check`.
- `lua-run.c`: runs a script with the Lua 5.5 library, built statically with
  musl. Built only when `LUA_SRC` names a Lua source tree:
  `make check LUA_SRC=/path/to/lua-5.5.1`.
- `examples/mesa/triangle.c`: draws a triangle with Mesa's software renderer
  through EGL. A glibc program with its libraries on the volume. Built by
  `make mesa` (uses podman; see the Makefile) and checked by `make check`
  when `build/mesa` exists.

## Limits

- Files are read-only and come only from the LaxFS volume on `nvme2`.
- No signal is ever delivered.
- Only ET_EXEC programs run. The bolt loads an interpreter (`PT_INTERP`) from
  the volume, but it does not load shared libraries itself: the interpreter does.
- The manifest cannot pass arguments or environment, so `lua-run` has its
  script compiled in instead of running the `lua` binary with arguments.
- Protections are not enforced.
- The heap and mmap addresses are fixed by this mode, not randomized.
