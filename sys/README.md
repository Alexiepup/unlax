# unlax kernel

The kernel in this directory is deliberately small. It boots, starts
userspace drivers, loads kernel extensions, and schedules processes. The
system itself (drivers, services, programs) lives in userspace under
`usr/`. Bolts (kernel extensions) live in `bolts/`, and every example is in
`examples/`.

License: GPL-2.0-or-later. `COPYING` holds the text of GPL version 2; every
source file carries an SPDX line saying "or later".

## What the kernel does

Boot, in order (`sys/kern/main.c`):

1. CPU and memory: GDT and TSS, IDT, physical memory from the bootloader's
   memory map, and a move to a high-half stack. Then the PCI bus is scanned
   once (`sys/arch/x86_64/pci.c`).
2. **Userspace drivers.** Every `userdrv` entry in the initrd becomes a
   process. It can touch only what its boot manifest grants: I/O ports,
   IRQ lines and device memory (see the grant syntax in `include/ulx/abi.h`).
3. **Kernel extensions**, in archive order:
   - **bolts** (`ULX_BOLT`) extend the kernel itself. A bolt may add system
     calls, numbered 64 to 255, through `ulx_syscall_register()`. Nothing
     else may touch the syscall table.
   - **drivers** (`ULX_DRIVER`) are ordinary kernel drivers. They use the
     general kernel API: IRQ lines, PCI devices, block devices, page
     allocation and logging. The NVMe driver is one (`drivers/nvme`).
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
                                context switch), gdt, idt, pic/PIT, serial, pci
      kern/                     main, proc/sched, trap, irq, ipc, syscall, vm, pmm,
                                elf (user programs), module (bolts/drivers), initrd,
                                block (block device registry), part (GPT and MBR
                                partitions), volume (LaxFS volumes), ksyms
                                (exported symbols for modules)
      lib/                      freestanding string functions
      grub/grub.cfg             boot menu (Multiboot 2)
      tools/mkinitrd.py        packs the boot archive
      tools/mkdisk.py          writes test disks with a GPT or an MBR
    usr/
      lib/                      userspace runtime: syscall wrappers, _start, linker script
    bolts/
      linux/                    the Linux compatibility bolt (see its README)
      threads/                  threads for the Linux mode: clone, futex (see its README)
    examples/                   example and test code, one directory per kind
      kernel/hello/             example bolt: adds syscall 64
      kernel/compat-demo/       example bolt: declares the "demo" compatibility mode
      kernel/cmos/              example kernel driver: reads the RTC
      kernel/laxcheck/          example kernel driver: reads a LaxFS volume on nvme2
      user/init/                first ordinary program
      user/uart/                userspace driver for COM1, serves IPC
      user/ticker/              userspace driver that waits on the timer IRQ
      user/lapic/               userspace driver that maps device memory (LAPIC)
      user/probe/               program with no grants; the kernel stops it on a port access
      user/compat/              program that runs under the "demo" compatibility mode
      linux/                    Linux-ABI test programs, run under the "linux" mode
      laxfs/root/               the files of the test LaxFS volume (build/laxfs.img)
    drivers/
      nvme/                     NVMe host driver: registers each controller's namespace
                                as a block device (nvme0, nvme1, ...)
    laxfs/                      the LaxFS filesystem core (portable C, linked into the
                                kernel) and its host tools; see laxfs/README.md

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

## PCI and block devices

The kernel scans every PCI bus once at boot and records each function with
its class code and its decoded base address registers. A driver asks for a
device by class (`ulx_pci_find`), turns on memory decoding and bus mastering
(`ulx_pci_enable`), and maps a memory BAR (`ulx_pci_map_bar`). The mapping is
uncached and lives in the device window, which is never freed.

A block device is a driver-owned `struct ulx_block_dev` with a sector size,
a sector count and three operations: read, write and flush. The driver
registers it with `ulx_block_register` while its module loads. Consumers
find it by name (`ulx_block_lookup`) and call `ulx_block_read`,
`ulx_block_write` or `ulx_block_flush`. The kernel checks that the device is
still registered and that the range lies inside it before the driver sees
the request. Buffers are ordinary kernel memory, so a driver copies through
its own DMA buffers. A module that owns a device cannot be unloaded.

The NVMe driver (`drivers/nvme`) polls for completions instead of taking
interrupts, and runs one command at a time per controller. Each data
transfer goes through a 128 KiB physically contiguous bounce buffer. It
uses one admin queue and one I/O queue of up to 64 entries, and supports
512-byte to 4 KiB sectors.

### Partitions

Every registered disk is scanned for a partition table. A valid GPT wins: its
header is at LBA 1 and is checked with its CRC, and so is the entries array.
If the primary header is damaged, the backup at the last sector is used. With
no GPT, the MBR at LBA 0 is read, including extended partitions and their
chain of logical partitions (numbered from 5). A protective MBR on its own
yields no partitions.

Each partition is registered as a block device named `<disk>p<number>`, such
as `nvme0p1` or `nvme1p6`. It takes the disk's owner, and its requests are
checked against the partition's own size before they are forwarded with an
offset added. Empty entries and anything outside the usable area are skipped.

`make check` regenerates two 16 MiB NVMe disks with `tools/mkdisk.py`:
`build/disk.img` has a GPT with two partitions, and `build/mbr.img` has an
MBR with a primary partition and a logical pair in an extended partition.
The `blockcheck` example writes a pattern across a command boundary on the
whole of `nvme0`, and a marker at the start of `nvme1p6`. The host checks
that the marker is at sector 14336 of the image.

### LaxFS volumes

A LaxFS volume starts at byte 0 of a block device. `ulx_volume_mount` takes a
device name, such as `nvme2`, and returns a handle. `ulx_volume_resolve` turns
an absolute path into an inode number, `ulx_volume_stat` gives the size and
mode, and `ulx_volume_read` copies file data out. The filesystem core is
portable C in `laxfs/`, linked into the kernel, so reads go through the block
layer with no copy in userspace. Volumes are read-only and are never unmounted.

Build a volume on the host with `laxfs/build/laxfs-mkfs DIR IMAGE [LABEL]`.
`make check` builds one from `examples/laxfs/root`, attaches it as `nvme2`, and
`examples/kernel/laxcheck` reads it at boot. Version 0 of the format differs
from `laxfs/DESIGN.md` in the ways `laxfs/include/laxfs/fs.h` lists.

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

A bolt can also add calls to a mode another bolt declared, with
`ulx_compat_extend(mode, nr, fn)`. The kernel calls the extension for that
number instead of the mode's handler, for every process in the mode. The mode
must already be registered, so the extending bolt loads after the bolt that
declares it. `bolts/threads` does this for the `linux` mode.

`examples/kernel/compat-demo` declares the `demo` mode, and `examples/user/compat`
runs under it.
In that mode, `getpid` is refused by the core table, the numbers `0x10` to
`0x12` mean write, getpid and exit, and a data page appears at `0x500000`.

## Linux compatibility

Not in the kernel. The Linux ABI is a bolt in `bolts/linux/`, outside this
directory; see `bolts/linux/README.md`. The kernel only provides what any
compatibility mode needs: the `syscall` instruction entry, per-process SSE
and FS state, and memory helpers for modes.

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
- **Block devices are synchronous.** A request returns when the device has
  answered, and at most eight devices can be registered. Consumers see only
  sector-sized requests; there is no page cache and no request queue yet.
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
- **User code may use SSE.** The kernel is built without it. SSE state is
  saved per process on every switch, so one process cannot corrupt another's.
- **Compatibility modes are fixed at boot.** Only the manifest selects one,
  and a mode has no hook for process exit or for a fault. A mode that
  misbehaves can break its own process, but the kernel still checks every
  user pointer the mode touches.
- **Module unload is not reachable from unprivileged code.** Only drivers may
  call it. The kernel does not yet have a notion of users or privilege levels
  beyond that.
