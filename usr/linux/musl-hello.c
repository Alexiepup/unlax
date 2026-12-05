// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * musl-hello.c - an ordinary C program, built with musl and linked
 * statically, the way a Linux distribution would build it.  It is not
 * written for unlax: it only knows the Linux system call ABI, through
 * musl.  The "linux" compatibility mode runs it (compat=linux).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/utsname.h>

int main(void)
{
	struct utsname u;
	char *p = malloc(4096);

	strcpy(p, "heap works\n");
	printf("hello from a real Linux program (musl, static)\n");
	fputs(p, stdout);
	uname(&u);
	printf("uname: %s, pid ok: %d\n", u.sysname, getpid() > 0);
	free(p);
	return 3;
}
