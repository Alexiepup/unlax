// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * init.c - the first ordinary program.  It is a client of the system the
 * drivers build: it finds the "uart" service and sends it a message, asks
 * the "hello" bolt for a result through a syscall the bolt added, and
 * waits for the ticker driver before it lets the machine power off.
 */
#include <ulx/abi.h>
#include "ulx.h"

#define BOLT_HELLO  SYS_BOLT_BASE   /* registered by examples/kernel/hello */

static const char message[] = "hello from init, through the uart driver\n";

int main(void)
{
	char ack[8];
	int uart = -1;
	int who = -1;
	long r;

	ulx_svc_register("init");
	ulx_puts("[init] started\n");

	for (int i = 0; i < 1000 && uart < 0; i++) {
		uart = (int)ulx_svc_lookup("uart");
		if (uart < 0)
			ulx_yield();
	}
	if (uart < 0) {
		ulx_puts("[init] no uart service\n");
		return 1;
	}

	ulx_ipc_send(uart, message, sizeof(message) - 1);
	ulx_ipc_recv(ack, sizeof(ack), NULL);

	r = ULX_SC1(BOLT_HELLO, 41);
	ulx_puts("[init] bolt syscall returned ");
	ulx_putu((uint64_t)r);
	ulx_puts("\n");

	/* Our call is done: tell the ticker it may take the bolt away now.
	 * (Without this it could unload first, depending on the scheduling.) */
	{
		long ticker = -1;

		for (int i = 0; i < 1000 && ticker < 0; i++) {
			ticker = ulx_svc_lookup("ticker");
			if (ticker < 0)
				ulx_yield();
		}
		if (ticker < 0)
			return 1;
		ulx_ipc_send((int)ticker, "go", 2);
	}

	/* wait for the ticker driver's "done" */
	ulx_ipc_recv(ack, sizeof(ack), &who);
	ulx_puts("[init] ticker finished\n");

	/* the ticker unloaded the bolt: its syscall must be gone now */
	r = ULX_SC1(BOLT_HELLO, 41);
	ulx_puts("[init] after unload, bolt syscall returned ");
	ulx_putd(r);
	ulx_puts("\n");
	ulx_puts("[init] shutting down\n");
	return 0;
}
