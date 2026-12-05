// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * signal.c - rt_sigaction and rt_sigprocmask.
 *
 * No signal is ever delivered in this kernel, so a handler is accepted and
 * never run.  The calls succeed, so programs whose start-up code installs
 * handlers (libc does) can go on.
 */
#include "linux.h"

#define LX_SIGKILL 9
#define LX_SIGSTOP 19

long lx_rt_sigaction(long sig, long act, long oact, long sigsetsize)
{
	static const uint8_t zero[32];        /* struct sigaction, all clear */

	(void)act;
	if (sigsetsize != 8)
		return -LX_EINVAL;
	if (sig < 1 || sig > 64 || sig == LX_SIGKILL || sig == LX_SIGSTOP)
		return -LX_EINVAL;
	if (oact && ulx_user_copy_out((uint64_t)oact, zero, sizeof(zero)) < 0)
		return -LX_EFAULT;
	return 0;
}

long lx_rt_sigprocmask(long how, long set, long oset, long sigsetsize)
{
	uint64_t none = 0;

	(void)how; (void)set;
	if (sigsetsize != 8)
		return -LX_EINVAL;
	if (oset && ulx_user_copy_out((uint64_t)oset, &none, sizeof(none)) < 0)
		return -LX_EFAULT;
	return 0;
}
