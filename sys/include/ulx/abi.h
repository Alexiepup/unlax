/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * abi.h - the contract between the unlax kernel and user programs.
 *
 * Syscalls are entered with `int $0x80`.  The number is passed in %rax,
 * arguments in %rdi, %rsi, %rdx, %r10, %r8, %r9 (same order as Linux),
 * and the result comes back in %rax.  Negative results are errors.
 *
 * Numbers 0..63 belong to the kernel core and never change.  Numbers
 * 64..255 are handed out to bolts (kernel extensions) at load time.
 */
#ifndef ULX_ABI_H
#define ULX_ABI_H

#define ULX_SYSCALL_VECTOR   0x80

/* core syscalls */
#define SYS_EXIT             0   /* (status)                       */
#define SYS_YIELD            1   /* ()                             */
#define SYS_GETPID           2   /* () -> pid                      */
#define SYS_CONSOLE_WRITE    3   /* (buf, len) -> len              */
#define SYS_IPC_SEND         4   /* (dst_pid, buf, len) -> 0       */
#define SYS_IPC_RECV         5   /* (buf, maxlen, *src_pid) -> len */
#define SYS_SVC_REGISTER     6   /* (name) -> 0, names this pid    */
#define SYS_SVC_LOOKUP       7   /* (name) -> pid or -1            */
#define SYS_IRQ_WAIT         8   /* (irq) -> 0, blocks until irq   */
#define SYS_IRQ_ENABLE       9   /* (irq) -> 0, unmask a line      */
#define SYS_MMIO_MAP        10   /* (phys, len) -> user va, granted */
#define SYS_MODULE_UNLOAD   11   /* (name) -> 0, drivers only       */
#define SYS_COUNT           12

/* first number a bolt may register */
#define SYS_BOLT_BASE       64
#define SYS_BOLT_LIMIT      256

/* IPC messages are copied through the kernel in fixed-size chunks */
#define IPC_MSG_MAX         256
#define SVC_NAME_MAX        32

/* Grant lists in boot manifests: name@io=3f8-3ff,60+irq=4+mem=fee00000-fee00fff
 * '+' separates fields, ',' separates ranges, '-' makes a range.
 *
 * A program may also name a compatibility mode a bolt declared:
 *   name@compat=MODE        (combine with other fields: name@compat=demo+io=...)
 * The mode replaces the system call table for that process, and may load
 * its image itself.  Drivers cannot use a mode.  See <ulx/module.h>. */

/* error values returned in %rax */
#define ULX_EINVAL          (-1)
#define ULX_ENOENT          (-2)
#define ULX_ENOMEM          (-3)
#define ULX_EBUSY           (-4)
#define ULX_EPERM           (-5)
#define ULX_EIO             (-6)
#define ULX_ENOSYS          (-38)

#endif /* ULX_ABI_H */
