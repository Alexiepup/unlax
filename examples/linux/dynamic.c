// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dynamic.c - a Linux program that is linked with shared libraries.
 *
 * Built with musl but not linked statically: its interpreter, the musl
 * dynamic linker, is read from the LaxFS volume (lib/ld-musl-x86_64.so.1),
 * and it maps the C library from there.  make check runs it in the "linux"
 * mode and expects its line and exit status 0.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
	char *p = malloc(64);

	if (!p)
		return 1;
	strcpy(p, "hello from a dynamically linked program");
	printf("dynamic: %s (%zu bytes)\n", p, strlen(p));
	free(p);
	return 0;
}
