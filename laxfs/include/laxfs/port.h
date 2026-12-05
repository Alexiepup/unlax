/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * port.h - the few libc functions the core needs.
 *
 * The core does not include <string.h>: the kernel has no C library, and
 * the kernel's own declarations of these functions match the ones below.
 * Each host or kernel adapter provides these four functions.
 */
#ifndef LAXFS_PORT_H
#define LAXFS_PORT_H

#include <stddef.h>

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#endif
