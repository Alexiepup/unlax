/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ulx.h - the userspace runtime: system call wrappers for the unlax kernel.
 *
 * The numbers and error codes come from sys/include/ulx/abi.h, which is
 * the only contract between the kernel and this library.
 */
#ifndef ULX_USR_H
#define ULX_USR_H

#include <stddef.h>
#include <stdint.h>
#include <ulx/abi.h>

/* raw system call: number plus up to six arguments */
static inline long ulx_syscall6(long nr, long a0, long a1, long a2,
				long a3, long a4, long a5)
{
	register long r10 __asm__("r10") = a3;
	register long r8  __asm__("r8")  = a4;
	register long r9  __asm__("r9")  = a5;
	long ret;

	__asm__ volatile("int $0x80"
			 : "=a"(ret)
			 : "a"(nr), "D"(a0), "S"(a1), "d"(a2),
			   "r"(r10), "r"(r8), "r"(r9)
			 : "memory", "rcx", "r11");
	return ret;
}

#define ULX_SC0(nr)              ulx_syscall6((nr), 0, 0, 0, 0, 0, 0)
#define ULX_SC1(nr, a)           ulx_syscall6((nr), (long)(a), 0, 0, 0, 0, 0)
#define ULX_SC2(nr, a, b)        ulx_syscall6((nr), (long)(a), (long)(b), 0, 0, 0, 0)
#define ULX_SC3(nr, a, b, c)     ulx_syscall6((nr), (long)(a), (long)(b), (long)(c), 0, 0, 0)

[[noreturn]] static inline void ulx_exit(int status)
{
	ULX_SC1(SYS_EXIT, status);
	for (;;)
		;
}

static inline void ulx_yield(void)
{
	ULX_SC0(SYS_YIELD);
}

static inline long ulx_getpid(void)
{
	return ULX_SC0(SYS_GETPID);
}

static inline long ulx_write(const void *buf, size_t len)
{
	return ULX_SC2(SYS_CONSOLE_WRITE, buf, len);
}

static inline long ulx_ipc_send(int dst, const void *buf, size_t len)
{
	return ULX_SC3(SYS_IPC_SEND, dst, buf, len);
}

/* Blocks until a message arrives. Returns its length; *src gets the sender. */
static inline long ulx_ipc_recv(void *buf, size_t maxlen, int *src)
{
	return ULX_SC3(SYS_IPC_RECV, buf, maxlen, src);
}

static inline long ulx_svc_register(const char *name)
{
	return ULX_SC1(SYS_SVC_REGISTER, name);
}

static inline long ulx_svc_lookup(const char *name)
{
	return ULX_SC1(SYS_SVC_LOOKUP, name);
}

static inline long ulx_irq_wait(unsigned irq)
{
	return ULX_SC1(SYS_IRQ_WAIT, irq);
}

static inline long ulx_irq_enable(unsigned irq)
{
	return ULX_SC1(SYS_IRQ_ENABLE, irq);
}

/* Map granted device memory; returns the user address or a negative error. */
static inline long ulx_mmio_map(uint64_t phys, size_t len)
{
	return ULX_SC2(SYS_MMIO_MAP, phys, len);
}

/* Unload a bolt or driver by name (drivers only). */
static inline long ulx_module_unload(const char *name)
{
	return ULX_SC1(SYS_MODULE_UNLOAD, name);
}

/* ---- port I/O: allowed only for ports the boot manifest grants ---- */

static inline void ulx_outb(uint16_t port, uint8_t v)
{
	__asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint8_t ulx_inb(uint16_t port)
{
	uint8_t v;
	__asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
	return v;
}

/* ---- tiny output helpers ---- */

size_t ulx_strlen(const char *s);
void ulx_puts(const char *s);
void ulx_putu(uint64_t v);
void ulx_putd(int64_t v);
void ulx_puthex(uint64_t v);

#endif /* ULX_USR_H */
