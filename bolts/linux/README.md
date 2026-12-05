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
| 9   | mmap            | anonymous mappings only, zeroed                        |
| 10  | mprotect        | accepted; protections are not enforced                 |
| 11  | munmap          | unmaps and frees the pages                             |
| 12  | brk             | one heap, growing from `0x10000000000`                 |
| 13  | rt_sigaction    | accepted; no signal is ever delivered                  |
| 14  | rt_sigprocmask  | accepted; no signal is ever delivered                  |
| 16  | ioctl           | `-ENOTTY`: there are no terminals                      |
| 20  | writev          | as `write`, for each vector                            |
| 21  | access          | `F_OK` and `R_OK`; `W_OK` is `-EROFS`                  |
| 39  | getpid          | the process's pid                                      |
| 60  | exit            | ends the process                                       |
| 63  | uname           | sysname `Linux`, machine `x86_64`                      |
| 158 | arch_prctl      | `ARCH_SET_FS` and `ARCH_GET_FS`; FS base saved per thread |
| 217 | getdents64      | the entries of an open directory                       |
| 218 | set_tid_address | returns the pid                                        |
| 231 | exit_group      | ends the process                                       |
| 257 | openat          | as `open`; `dirfd` must be `AT_FDCWD`                  |
| 262 | newfstatat      | as `stat`; `AT_EMPTY_PATH` gives `fstat`               |
| 269 | faccessat       | as `access`                                            |

Every other number returns `-ENOSYS`.

## Files

`vfs.c` serves the files of the LaxFS volume on the block device `nvme2`
(`LX_VOLUME` in that file), read-only. The volume is mounted the first time a
program opens a file. Paths are resolved from the volume's root, since a process
has no current directory, so a relative path is also taken from the root.

Each process's open files are a table of 128 entries in one kernel page, kept
in the block that brk and mmap also use (`lx_mm()` in `mode.c`). The page is
taken on the first open and is not freed at exit, because a mode has no exit
hook yet, so each process that opens files leaves one page behind.

Calls that create or end threads, and the waits that threads use, are in the
threads bolt (`bolts/threads`), which extends this mode.

## Start-up

The mode's loader maps the static ELF image, then writes `argc` (1),
`argv[0]`, an empty environment and the auxiliary vector (program headers,
page size, entry, random bytes) onto the top stack page. The start-up
`AT_RANDOM` bytes are fixed, not random.

## Tests

Four programs under `examples/linux/` run in this mode:

- `hello.c`: freestanding, makes raw Linux calls, no libc. Checked by `make check`.
- `musl-hello.c`: an ordinary C program built statically with `musl-gcc`
  (printf, malloc, uname, getpid, exit status 3). Checked by `make check`.
- `volume.c`: the same kind of program, reading `/hello.txt`, a 10000-byte file
  checked byte by byte, a seek, a directory listing and two refusals from the
  LaxFS volume. Checked by `make check`.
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
