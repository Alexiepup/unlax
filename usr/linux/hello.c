// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * hello.c - a Linux x86_64 program: no libc, no unlax runtime.  It calls the
 * kernel with the Linux ABI (syscall instruction), so it runs only in the
 * "linux" compatibility mode (compat=linux in the boot manifest).
 */
#include <stddef.h>

static long lsys(long nr, long a0, long a1, long a2)
{
	long ret;

	__asm__ volatile("syscall"
			 : "=a"(ret)
			 : "a"(nr), "D"(a0), "S"(a1), "d"(a2)
			 : "rcx", "r11", "memory");
	return ret;
}

static size_t slen(const char *s)
{
	size_t n = 0;

	while (s[n])
		n++;
	return n;
}

static void say(const char *s)
{
	lsys(1, 1, (long)s, (long)slen(s));    /* write(1, s, len) */
}

__asm__(".globl _start\n"
	"_start:\n"
	"\tandq $-16, %rsp\n"
	"\tcall linux_main\n"
	"1:\tjmp 1b\n");

void linux_main(void)
{
	char uts[390];
	long pid;

	say("hello from a Linux x86_64 binary\n");

	pid = lsys(39, 0, 0, 0);               /* getpid */
	if (pid > 0)
		say("getpid ok\n");

	lsys(63, (long)uts, 0, 0);             /* uname */
	say("uname: ");
	lsys(1, 1, (long)uts, 5);              /* the sysname field: "Linux" */
	say("\n");

	if (lsys(9999, 0, 0, 0) == -38)        /* not a call the mode has */
		say("ENOSYS for unknown call\n");

	lsys(231, 0, 0, 0);                    /* exit_group(0) */
}
