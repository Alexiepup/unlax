// SPDX-License-Identifier: GPL-2.0-or-later
/* ulx.c - small helpers shared by user programs. */
#include "ulx.h"

size_t ulx_strlen(const char *s)
{
	size_t n = 0;
	while (s[n])
		n++;
	return n;
}

void ulx_puts(const char *s)
{
	ulx_write(s, ulx_strlen(s));
}

void ulx_putd(int64_t v)
{
	if (v < 0) {
		ulx_write("-", 1);
		ulx_putu((uint64_t)-(v + 1) + 1);
	} else {
		ulx_putu((uint64_t)v);
	}
}

void ulx_puthex(uint64_t v)
{
	static const char digits[] = "0123456789abcdef";
	char buf[16];
	int n = 0;

	do {
		buf[n++] = digits[v & 0xf];
		v >>= 4;
	} while (v);
	while (n)
		ulx_write(&buf[--n], 1);
}

void ulx_putu(uint64_t v)
{
	char buf[24];
	int n = 0;

	do {
		buf[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	while (n)
		ulx_write(&buf[--n], 1);
}
