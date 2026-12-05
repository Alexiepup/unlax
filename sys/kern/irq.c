// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * irq.c - hardware interrupt lines.
 *
 * Each IRQ line has at most one kernel handler (a kernel driver) and at
 * most one waiting process (a userspace driver).  Interrupts are counted,
 * so an IRQ that fires while nobody waits is not lost.  The waiter blocks
 * in SYS_IRQ_WAIT and is woken by the next interrupt.
 */
#include <ulx/kernel.h>
#include "kern.h"

#define IRQ_LINES 16

struct irq_line {
	ulx_irq_handler_fn kfn;
	void *karg;
	struct proc *waiter;
	uint8_t pending;
};

static struct irq_line lines[IRQ_LINES];

void irq_dispatch(unsigned irq)
{
	struct irq_line *l;

	if (irq >= IRQ_LINES)
		return;
	l = &lines[irq];

	if (l->kfn)
		l->kfn(l->karg);
	if (l->pending < 255)
		l->pending++;
	if (l->waiter) {
		struct proc *w = l->waiter;
		l->waiter = NULL;
		proc_wake(w);
	}
}

/* Called by a userspace driver.  Returns once the line has fired. */
int irq_wait_user(unsigned irq)
{
	struct irq_line *l;

	if (irq >= IRQ_LINES)
		return ULX_EINVAL;
	l = &lines[irq];

	for (;;) {
		if (l->pending) {
			l->pending--;
			return 0;
		}
		if (l->waiter && l->waiter != cur_proc)
			return ULX_EBUSY;
		l->waiter = cur_proc;
		proc_block(BLOCK_IRQ);
	}
}

void irq_kernel_detach(unsigned irq)
{
	if (irq < IRQ_LINES) {
		lines[irq].kfn = NULL;
		lines[irq].karg = NULL;
	}
}

int irq_kernel_attach(unsigned irq, ulx_irq_handler_fn fn, void *arg)
{
	if (irq >= IRQ_LINES || lines[irq].kfn)
		return ULX_EBUSY;
	lines[irq].kfn = fn;
	lines[irq].karg = arg;
	return 0;
}

void irq_enable_line(unsigned irq)
{
	if (irq < IRQ_LINES)
		pic_unmask(irq);
}
