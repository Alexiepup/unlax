/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * kernel.h - core declarations shared by every part of the unlax kernel.
 *
 * Address-space layout (x86_64):
 *
 *   0x0000000000400000  user programs (ET_EXEC, linked at 4 MiB)
 *   0x00007ff000000000  user stacks (one 64 KiB stack per process)
 *   0xffff800000000000  direct map of physical memory 0..4 GiB
 *   0xffffffff80000000  kernel image (physical 0..1 GiB, text at +1 MiB)
 *   0xffffffffc0000000  loadable kernel modules (bolts and drivers)
 */
#ifndef ULX_KERNEL_H
#define ULX_KERNEL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define PAGE_SIZE       4096ULL
#define PAGE_SHIFT      12

#define DIRECT_BASE     0xffff800000000000ULL
#define DIRECT_LIMIT    (4ULL << 30)           /* first 4 GiB */
#define KERNEL_BASE     0xffffffff80000000ULL
#define MODULE_BASE     0xffffffffc0000000ULL
#define MODULE_LIMIT    0xffffffffe0000000ULL
#define DEVICE_BASE     0xffffffffe0000000ULL  /* uncached device registers */
#define DEVICE_LIMIT    0xfffffffff0000000ULL
#define USER_CODE_BASE  0x0000000000400000ULL
#define USER_STACK_TOP  0x00007ff000000000ULL
#define USER_STACK_SIZE (64ULL << 10)

#define PHYS_TO_VIRT(p) ((void *)((uintptr_t)(p) + DIRECT_BASE))
#define VIRT_TO_PHYS(v) ((uint64_t)((uintptr_t)(v) - DIRECT_BASE))

#define ALIGN_UP(x, a)   (((x) + ((a) - 1)) & ~((uintptr_t)(a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((uintptr_t)(a) - 1))
#define ARRAY_SIZE(a)    (sizeof(a) / sizeof((a)[0]))

#define __noreturn  __attribute__((noreturn))
#define __used      __attribute__((used))
#define __section(s) __attribute__((section(s)))

/* printf-style logging to the early console (COM1) */
int kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kputs(const char *s);

#define kinfo(...)  kprintf("[ulx] " __VA_ARGS__)
#define kwarn(...)  kprintf("[ulx] warning: " __VA_ARGS__)

__noreturn void panic(const char *msg);
__noreturn void kexit(int code);   /* power off the machine (QEMU isa-debug-exit) */

/* string and memory helpers (lib/string.c) */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strncpy(char *dst, const char *src, size_t n);

#endif /* ULX_KERNEL_H */
