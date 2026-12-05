// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ticker.c - a userspace driver that waits on the timer interrupt.
 *
 * It sleeps in SYS_IRQ_WAIT, which the kernel wakes on every IRQ 0 (the
 * 100 Hz PIT).  After three ticks it exits.  It shows that a driver can
 * handle hardware interrupts without ever running in kernel mode.
 */
#include <ulx/abi.h>
#include "ulx.h"

int main(void)
{
	char go[8];
	int from = -1;

	ulx_svc_register("ticker");
	ulx_irq_enable(0);
	for (unsigned i = 1; i <= 3; i++) {
		ulx_irq_wait(0);
		ulx_puts("[ticker] tick ");
		ulx_putu(i);
		ulx_puts("\n");
	}

	/* wait for init's go-ahead: it has made its call to the bolt, so the
	 * bolt may be taken away now */
	ulx_ipc_recv(go, sizeof(go), &from);

	/* the bolt "hello" is no longer needed: unload it; init will see
	 * its syscall disappear */
	ulx_puts("[ticker] unloading bolt 'hello'\n");
	if (ulx_module_unload("hello") < 0)
		ulx_puts("[ticker] unload failed\n");

	/* tell init we are done, so it does not power the machine off first */
	long init = ulx_svc_lookup("init");
	if (init >= 0)
		ulx_ipc_send((int)init, "done", 4);
	return 0;
}
