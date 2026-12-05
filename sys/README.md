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
      drivers/cmos/             example kernel driver: reads the RTC
      grub/grub.cfg             boot menu (Multiboot 2)
      tools/mkinitrd.py        packs the boot archive
    usr/
      lib/                      userspace runtime: syscall wrappers, _start, linker script
      drivers/uart/             userspace driver for COM1, serves IPC
      drivers/ticker/           userspace driver that waits on the timer IRQ
      drivers/lapic/            userspace driver that maps device memory (LAPIC)
      probe/                    program with no grants; the kernel stops it on a port access
      init/                     first ordinary program

## Build and run

    make            # kernel, extensions, userspace, initrd, build/unlax.iso
    make run        # boot under QEMU with the serial console on this terminal
    make check      # boot under QEMU and verify the boot log

Needed: gcc, binutils, make, python3, grub2-mkrescue (with xorriso and the
i386-pc modules) and qemu-system-x86_64. The kernel is built freestanding,
without SSE, and does not need a cross compiler.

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
- **Module unload is not reachable from unprivileged code.** Only drivers may
  call it. The kernel does not yet have a notion of users or privilege levels
  beyond that.
