// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * printf.c - kernel logging and panic.
 *
 * kprintf() writes to the early console (arch/x86_64/serial.c).  It has
 * no locking: the kernel is not preemptible and only one CPU runs.
 */
#include <stdarg.h>
#include <ulx/kernel.h>
#include <ulx/arch.h>

void console_putc(char c);   /* arch/x86_64/serial.c */

void kputs(const char *s)
{
	while (*s)
		console_putc(*s++);
}

static void put_unsigned(uint64_t v, unsigned base, int upper, int width,
			 char pad)
{
	char buf[32];
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	int n = 0;

	do {
		buf[n++] = digits[v % base];
		v /= base;
	} while (v);
	while (n < width)
		buf[n++] = pad;
	while (n)
		console_putc(buf[--n]);
}

static void put_signed(int64_t v, int width, char pad)
{
	uint64_t u;

	if (v < 0) {
		console_putc('-');
		u = (uint64_t)(-(v + 1)) + 1;
		if (width)
			width--;
	} else {
		u = (uint64_t)v;
	}
	put_unsigned(u, 10, 0, width, pad);
}

int kprintf(const char *fmt, ...)
{
	va_list ap;
	int count = 0;

	va_start(ap, fmt);
	for (; *fmt; fmt++) {
		int width = 0, is_long = 0;
		char pad = ' ';

		if (*fmt != '%') {
			console_putc(*fmt);
			count++;
			continue;
		}
		fmt++;
		if (*fmt == '0') {
			pad = '0';
			fmt++;
		}
		while (*fmt >= '0' && *fmt <= '9') {
			width = width * 10 + (*fmt - '0');
			fmt++;
		}
		while (*fmt == 'l' || *fmt == 'z') {
			is_long = 1;
			fmt++;
		}

		switch (*fmt) {
		case 'd':
		case 'i':
			if (is_long)
				put_signed(va_arg(ap, int64_t), width, pad);
			else
				put_signed(va_arg(ap, int), width, pad);
			break;
		case 'u':
			put_unsigned(is_long ? va_arg(ap, uint64_t)
					     : va_arg(ap, unsigned int),
				     10, 0, width, pad);
			break;
		case 'x':
		case 'X':
			put_unsigned(is_long ? va_arg(ap, uint64_t)
					     : va_arg(ap, unsigned int),
				     16, *fmt == 'X', width, pad);
			break;
		case 'p':
			kputs("0x");
			put_unsigned((uintptr_t)va_arg(ap, void *), 16, 0, 16, '0');
			break;
		case 'c':
			console_putc((char)va_arg(ap, int));
			break;
		case 's': {
			const char *s = va_arg(ap, const char *);
			if (!s)
				s = "(null)";
			kputs(s);
			break;
		}
		case '%':
			console_putc('%');
			break;
		case '\0':
			va_end(ap);
			return count;
		default:
			console_putc('%');
			console_putc(*fmt);
			break;
		}
		count++;
	}
	va_end(ap);
	return count;
}

__noreturn void panic(const char *msg)
{
	irq_disable();
	kprintf("\n[ulx] PANIC: %s\n", msg);
	kexit(0x3f);
}
