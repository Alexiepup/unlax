// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * probe.c - a program with no hardware grants.  It tries to write to a
 * port it was never granted.  The CPU refuses through the I/O bitmap, the
 * kernel reports a general protection fault, and ends the process.
 */
#include <ulx/abi.h>
#include "ulx.h"

int main(void)
{
	ulx_puts("[probe] writing to port 0x60 without a grant\n");
	ulx_outb(0x60, 0);
	ulx_puts("[probe] survived: the I/O bitmap did not work\n");
	return 0;
}
