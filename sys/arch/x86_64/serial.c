// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * serial.c - the early console: a 16550 UART on COM1 (I/O port 0x3f8).
 *
 * QEMU routes this to the terminal with `-serial stdio`.  Userspace
 * drivers may also program the same UART; see examples/user/uart.
 */
#include <ulx/kernel.h>
#include <ulx/arch.h>

#define COM1          0x3f8
#define UART_THR      (COM1 + 0)   /* transmit holding (write) */
#define UART_IER      (COM1 + 1)
#define UART_FCR      (COM1 + 2)
#define UART_LCR      (COM1 + 3)
#define UART_MCR      (COM1 + 4)
#define UART_LSR      (COM1 + 5)
#define LSR_THRE      0x20

static int serial_ready;

void serial_init(void)
{
	outb(UART_IER, 0x00);           /* no interrupts: we poll          */
	outb(UART_LCR, 0x80);           /* DLAB on                          */
	outb(COM1 + 0, 0x01);           /* divisor 1 -> 115200 baud        */
	outb(COM1 + 1, 0x00);
	outb(UART_LCR, 0x03);           /* 8 data bits, no parity, 1 stop  */
	outb(UART_FCR, 0xc7);           /* FIFOs on, cleared, 14-byte      */
	outb(UART_MCR, 0x0b);           /* DTR, RTS, OUT2                  */
	serial_ready = 1;
}

static void serial_putc(char c)
{
	if (!serial_ready)
		return;
	while (!(inb(UART_LSR) & LSR_THRE))
		;
	outb(UART_THR, (uint8_t)c);
}

void console_putc(char c)
{
	if (c == '\n')
		serial_putc('\r');
	serial_putc(c);
}

/* Power off through QEMU's isa-debug-exit device (port 0xf4).  QEMU then
 * exits with status (code << 1) | 1.  On real hardware this is a no-op
 * and we halt. */
void kexit(int code)
{
	outb(0xf4, (uint8_t)code);
	for (;;) {
		irq_disable();
		cpu_halt();
	}
}
