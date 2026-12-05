# unlax kernel

The kernel in this directory is deliberately small. It boots, starts
userspace drivers, loads kernel extensions, and schedules processes. The
system itself (drivers, services, programs) lives in userspace under
`usr/` and in the extensions under `sys/bolts/` and `sys/drivers/`.

License: GPL-2.0-or-later. `COPYING` holds the text of GPL version 2; every
source file carries an SPDX line saying "or later".

## What the kernel does

Boot, in order (`sys/kern/main.c`):

1. CPU and memory: GDT and TSS, IDT, physical memory from the bootloader's
   memory map, and a move to a high-half stack.
2. **Userspace drivers.** Every `userdrv` entry in the initrd becomes a
   process. It can touch only what its boot manifest grants: I/O ports,
   IRQ lines and device memory (see the grant syntax in `include/ulx/abi.h`).
3. **Kernel extensions**, in archive order:
   - **bolts** (`ULX_BOLT`) extend the kernel itself. A bolt may add system
     calls, numbered 64 to 255, through `ulx_syscall_register()`. Nothing
     else may touch the syscall table.
   - **drivers** (`ULX_DRIVER`) are ordinary kernel drivers. They use the
     general kernel API: IRQ lines, page allocation and logging.
4. **init programs** become ordinary processes.
5. The scheduler starts: round-robin and preemptive, 100 Hz PIT tick.
   When every ordinary program has exited, the machine powers off.
   Drivers do not hold the machine up.

The kernel offers these core system calls (`sys/include/ulx/abi.h`):
`exit`, `yield`, `getpid`, `console_write`, `ipc_send`, `ipc_recv`,
`svc_register`, `svc_lookup`, `irq_wait`, `irq_enable`, `mmio_map`,
`module_unload`.

Everything else is either a bolt or a userspace program.

## Layout

    sys/
      linker.ld                 kernel image layout (higher half, 0xffffffff80000000)
      include/ulx/              public headers: abi.h is the userspace contract,
                                module.h is the bolt/driver API
      arch/x86_64/              boot.S (32 to 64-bit entry), isr.S (trap entry and
                                context switch), gdt, idt, pic/PIT, serial
      kern/                     main, proc/sched, trap, irq, ipc, syscall, vm, pmm,
                                elf (user programs), module (bolts/drivers), initrd,
                                ksyms (exported symbols for modules)
      lib/                      freestanding string functions
      bolts/hello/              example bolt: adds syscall 64
      bolts/compat-demo/        example bolt: declares the "demo" compatibility mode
      bolts/linux/              bolt: declares the "linux" mode (Linux x86_64 ABI)
      drivers/cmos/             example kernel driver: reads the RTC
      grub/grub.cfg             boot menu (Multiboot 2)
      tools/mkinitrd.py        packs the boot archive
    usr/
      lib/                      userspace runtime: syscall wrappers, _start, linker script
      drivers/uart/             userspace driver for COM1, serves IPC
      drivers/ticker/           userspace driver that waits on the timer IRQ
      drivers/lapic/            userspace driver that maps device memory (LAPIC)
      probe/                    program with no grants; the kernel stops it on a port access
      compat/                   program that runs under the "demo" compatibility mode
      linux/                    Linux x86_64 program, no libc; runs under "linux"
      init/                     first ordinary program

## Build and run

    make            # kernel, extensions, userspace, initrd, build/unlax.iso
    make run        # boot under QEMU with the serial console on this terminal
    make check      # boot under QEMU and verify the boot log

Needed: gcc, binutils, make, python3, grub2-mkrescue (with xorriso and the
i386-pc modules) and qemu-system-x86_64. The Linux test program needs
`musl-gcc` (the musl package). `LUA_SRC` is optional; see above. The kernel
is built freestanding, without SSE, and does not need a cross compiler.

## Capabilities

A process starts with no hardware access. The boot manifest grants it
capabilities, written after `@` in the initrd name:

    uart@io=3f8-3ff             I/O ports (checked by the CPU, per-process bitmap)
    ticker@irq=0                IRQ lines it may wait on or unmask
    lapic@mem=fee00000-fee00fff physical ranges it may map with mmio_map

Port grants are enforced by the CPU: the kernel keeps an I/O bitmap per
process and loads it into the TSS when the process gets the CPU. A write
to a port outside the bitmap is a general protection fault, and the kernel
ends the process.

Unloading modules (`module_unload`) is limited to driver processes.

## Compatibility modes

A bolt can change how a process is loaded and how its system calls behave.
It declares a mode with `ulx_compat_register()`, giving it:

- `load`: builds the address space from the program image. It may use the
  ordinary ELF loader or read the image some other way, and may map extra
  pages before the program runs.
- `syscall`: handles every system call of a process in the mode. The core
  and bolt tables are not consulted for that process.

A process joins a mode only in its boot manifest: `name@compat=MODE`. A
process cannot opt itself in, and drivers cannot use a mode. An unknown mode
name fails the process at start-up. A bolt cannot be unloaded while a process
is running in one of its modes (`ULX_EBUSY`).

`bolts/compat-demo` declares the `demo` mode, and `compat/` runs under it.
In that mode, `getpid` is refused by the core table, the numbers `0x10` to
`0x12` mean write, getpid and exit, and a data page appears at `0x500000`.

## Linux compatibility

`bolts/linux` declares the `linux` mode. A program built for the Linux x86_64
ABI enters the kernel with the `syscall` instruction, which the kernel
handles with its own entry stub (`syscall_entry` in `arch/x86_64/isr.S`).
Only a process in a compatibility mode has a table for that instruction;
any other process gets `-ENOSYS`.

The ABI (numbers, registers, `-errno` returns) follows the Linux tree's
`arch/x86/entry/syscalls/syscall_64.tbl`. The mode's loader builds the
start-up stack that a Linux `_start` expects: `argc` (1), `argv[0]`, an empty
environment, and the auxiliary vector (program headers, page size, entry,
random bytes). The calls implemented are:

| nr  | call            | behaviour here                                         |
|-----|-----------------|--------------------------------------------------------|
| 0   | read            | fd 0 gives end of file; other fds `-EBADF`             |
| 1   | write           | fd 1 and 2 go to the console; other fds `-EBADF`       |
| 9   | mmap            | anonymous mappings only, zeroed                        |
| 10  | mprotect        | accepted; protections are not enforced                 |
| 11  | munmap          | unmaps and frees the pages                             |
| 12  | brk             | one heap, growing from `0x10000000000`                 |
| 13  | rt_sigaction    | accepted; no signal is ever delivered                  |
| 14  | rt_sigprocmask  | accepted; no signal is ever delivered                  |
| 16  | ioctl           | `-ENOTTY`: there are no terminals                      |
| 20  | writev          | as `write`, for each vector                            |
| 39  | getpid          | the process's pid                                      |
| 60  | exit            | ends the process                                       |
| 63  | uname           | sysname `Linux`, machine `x86_64`                      |
| 158 | arch_prctl      | `ARCH_SET_FS` and `ARCH_GET_FS`; the FS base is saved per process |
| 218 | set_tid_address | returns the pid                                        |
| 231 | exit_group      | ends the process                                       |

Every other number returns `-ENOSYS`.

Three test programs run under the mode, and `make check` verifies the output
of the first two:

- `usr/linux/hello.c`: freestanding, makes raw Linux calls, no libc.
- `usr/linux/musl-hello.c`: an ordinary C program built statically with
  `musl-gcc`. It uses `printf`, `malloc`, `uname` and `getpid`, and exits
  with status 3.
- `usr/linux/lua-run.c`: runs a script with the Lua 5.5 library, built
  statically with musl. It is built only when `LUA_SRC` names a Lua source
  tree (`make check LUA_SRC=/path/to/lua-5.5.1`).

Limits: there are no files, so programs cannot open anything; no signal is
ever delivered; dynamic linking is not supported (the image must be a static
ET_EXEC); the manifest cannot pass arguments or environment, so `lua-run` has
its script compiled in rather than running the `lua` binary with arguments.

## Design notes and known limits

- **Modules are relocatable ELF objects** (ET_REL), loaded at boot from the
  initrd. The loader places their allocated sections in a window at
  `0xffffffffc0000000`, applies relocations, resolves undefined symbols
  against `kern/ksyms.c` and refuses unknown symbols. A module's `exit()`
  runs on unload, and its syscalls, IRQ lines and pages are released.
  Module virtual addresses are not reused after unload; the window only
  grows.
- **Address spaces are freed on exit.** A dead process's page tables, user
  pages and kernel stack return to the allocator, and its service names and
  port bitmap are dropped. Zombies are reaped from the scheduler, because a
  process cannot free the stack it is still running on.
- **User pages are readable, writable and executable.** The kernel does not
  enforce W^X or NX. That fits the project's stated goal of not prioritising
  security, but it is a choice, not an oversight.
- **Single CPU.** The scheduler and the interrupt path assume one processor.
  SMP needs per-CPU state, locks and an APIC setup. Not started.
- **The kernel is non-preemptive.** Interrupts are off while the kernel runs,
  except while the CPU is idle waiting for a wake-up. This is deliberate: it
  keeps kernel code free of locks.
- **Messages are copied through the kernel**, capped at 256 bytes, queued
  per process (8 deep). A send fails rather than blocks when the queue is
  full, so the sender decides what to do.
- **Device memory is uncached and never freed.** `mmio_map` maps the frames
  with cache-disable and marks them so teardown does not return them to RAM.
- **The Linux mode has no files, signals or threads.** Its calls are listed
  above; everything else returns `-ENOSYS`.
- **User code may use SSE.** The kernel is built without it. SSE state is
  saved per process on every switch, so one process cannot corrupt another's.
- **Compatibility modes are fixed at boot.** Only the manifest selects one,
  and a mode has no hook for process exit or for a fault. A mode that
  misbehaves can break its own process, but the kernel still checks every
  user pointer the mode touches.
- **Module unload is not reachable from unprivileged code.** Only drivers may
  call it. The kernel does not yet have a notion of users or privilege levels
  beyond that.
