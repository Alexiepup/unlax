// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * pic.c - legacy 8259 interrupt controllers and the 8254 PIT timer.
 *
 * The PICs are remapped so IRQ0..15 land on vectors 32..47, clear of the
 * CPU exceptions.  The PIT ticks IRQ0 at 100 Hz; the scheduler uses it
 * for preemption.
 */
#include <ulx/kernel.h>
#include <ulx/arch.h>

#define PIC1_CMD   0x20
#define PIC1_DATA  0x21
#define PIC2_CMD   0xa0
#define PIC2_DATA  0xa1
#define PIC_EOI    0x20

#define PIT_CH0    0x40
#define PIT_CMD    0x43
#define PIT_HZ     1193182u

#define IRQ_BASE   32

static uint16_t irq_mask_shadow = 0xffff;   /* all masked at start */

static void pic_write_mask(void)
{
	outb(PIC1_DATA, irq_mask_shadow & 0xff);
	outb(PIC2_DATA, (irq_mask_shadow >> 8) & 0xff);
}

void pic_init(void)
{
	/* ICW1: init + ICW4 needed */
	outb(PIC1_CMD, 0x11); io_wait();
	outb(PIC2_CMD, 0x11); io_wait();
	/* ICW2: vector offsets */
	outb(PIC1_DATA, IRQ_BASE);     io_wait();
	outb(PIC2_DATA, IRQ_BASE + 8); io_wait();
	/* ICW3: cascade wiring */
	outb(PIC1_DATA, 0x04); io_wait();
	outb(PIC2_DATA, 0x02); io_wait();
	/* ICW4: 8086 mode */
	outb(PIC1_DATA, 0x01); io_wait();
	outb(PIC2_DATA, 0x01); io_wait();

	irq_mask_shadow = 0xffff;
	pic_write_mask();
}

void pic_unmask(unsigned irq)
{
	if (irq >= 16)
		return;
	irq_mask_shadow &= ~(1u << irq);
	if (irq >= 8)
		irq_mask_shadow &= ~(1u << 2);   /* keep cascade open */
	pic_write_mask();
}

void pic_mask(unsigned irq)
{
	if (irq >= 16)
		return;
	irq_mask_shadow |= (1u << irq);
	pic_write_mask();
}

void pic_eoi(unsigned irq)
{
	if (irq >= 8)
		outb(PIC2_CMD, PIC_EOI);
	outb(PIC1_CMD, PIC_EOI);
}

void pit_init(unsigned hz)
{
	uint16_t div = (uint16_t)(PIT_HZ / hz);

	outb(PIT_CMD, 0x36);           /* channel 0, lo/hi, mode 3, binary */
	outb(PIT_CH0, div & 0xff);
	outb(PIT_CH0, div >> 8);
}
