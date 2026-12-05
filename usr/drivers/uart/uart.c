// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * uart.c - a userspace driver for the 16550 UART on COM1.
 *
 * The kernel does not know about serial ports beyond its early console.
 * This program owns COM1 at run time: it programs the chip with port I/O
 * (allowed because the kernel started it with IOPL 3), registers the
 * service "uart", and writes every message it receives to the wire.
 * Each message is acknowledged with "ok".
 */
#include <ulx/abi.h>
#include "ulx.h"

#define COM1      0x3f8
#define UART_THR  (COM1 + 0)
#define UART_LCR  (COM1 + 3)
#define UART_LSR  (COM1 + 5)

static void uart_init(void)
{
	ulx_outb(COM1 + 1, 0x00);   /* no interrupts                     */
	ulx_outb(UART_LCR, 0x80);   /* DLAB on                           */
	ulx_outb(COM1 + 0, 0x01);   /* divisor 1: 115200 baud            */
	ulx_outb(COM1 + 1, 0x00);
	ulx_outb(UART_LCR, 0x03);   /* 8N1                               */
	ulx_outb(COM1 + 2, 0xc7);   /* FIFOs                             */
	ulx_outb(COM1 + 4, 0x0b);   /* DTR, RTS, OUT2                    */
}

static void uart_putc(char c)
{
	while (!(ulx_inb(UART_LSR) & 0x20))
		;
	ulx_outb(UART_THR, (uint8_t)c);
}

static void uart_puts(const char *s)
{
	while (*s)
		uart_putc(*s++);
}

int main(void)
{
	char buf[IPC_MSG_MAX];
	int src = -1;

	uart_init();
	if (ulx_svc_register("uart") < 0)
		return 1;

	uart_puts("[uart] userspace driver owns COM1, service 'uart' up\r\n");

	for (;;) {
		long n = ulx_ipc_recv(buf, sizeof(buf), &src);

		for (long i = 0; i < n; i++) {
			if (buf[i] == '\n')
				uart_putc('\r');
			uart_putc(buf[i]);
		}
		ulx_ipc_send(src, "ok", 2);
	}
}
