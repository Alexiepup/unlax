// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * hello.c - a bolt: a kernel extension that adds a system call.
 *
 * The kernel knows nothing about "hello".  At boot the bolt installs
 * syscall SYS_BOLT_BASE (64); user programs call it like any other
 * syscall and get back their argument plus one.
 */
#include <ulx/kernel.h>
#include <ulx/module.h>
#include <ulx/abi.h>

static long sys_hello(long a0, long a1, long a2, long a3, long a4, long a5)
{
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
	kprintf("[bolt:hello] called with %ld\n", a0);
	return a0 + 1;
}

static int hello_init(void)
{
	int nr = ulx_syscall_register(SYS_BOLT_BASE, sys_hello, "hello");

	if (nr < 0)
		return -1;
	kinfo("bolt 'hello' added syscall %d\n", nr);
	return 0;
}

ULX_MODULE(ULX_BOLT, "hello", hello_init, NULL);
