// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * compat.c - a program that runs under the "demo" compatibility mode.
 *
 * Its boot manifest entry names the mode (compat=demo), so the kernel hands
 * every system call to the mode's handler.  The ordinary ulx_* output helpers
 * use the core write call, which this mode does not have, so the program
 * writes through the mode's own numbers.  The mode also mapped a data page at
 * 0x500000 before this program started; the program asks the mode to print it.
 */
#include <ulx/abi.h>
#include "ulx.h"

#define DEMO_WRITE   0x10
#define DEMO_GETPID  0x11
#define DEMO_EXIT    0x12
#define DEMO_PAGE    0x500000L

static void say(const char *s)
{
	size_t n = 0;

	while (s[n])
		n++;
	ULX_SC2(DEMO_WRITE, s, n);
}

int main(void)
{
	long pid, core;

	say("hello through the demo table\n");

	pid = ULX_SC0(DEMO_GETPID);
	if (pid == 4242)
		say("getpid answered by the mode: 4242\n");

	core = ULX_SC0(SYS_GETPID);
	if (core == ULX_ENOSYS)
		say("core getpid refused\n");

	ULX_SC2(DEMO_WRITE, DEMO_PAGE, 13);    /* "data page ok\n", mapped by the mode */

	ULX_SC1(DEMO_EXIT, 0);
	return 0;
}
