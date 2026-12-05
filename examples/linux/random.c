// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * random.c - getrandom on the Linux compatibility mode.
 *
 * Checks what a program can see: the bytes are the length asked for, two
 * draws differ, and the bits are not all one value.  This does not test
 * that the bytes are unpredictable; the kernel's boot log says which entropy
 * source seeded the generator.  make check expects the final line and exit
 * status 0.
 */
#include <stdio.h>
#include <string.h>
#include <sys/random.h>

static int popcount_bytes(const unsigned char *p, size_t n)
{
	int ones = 0;

	for (size_t i = 0; i < n; i++)
		for (int b = 0; b < 8; b++)
			ones += (p[i] >> b) & 1;
	return ones;
}

int main(void)
{
	unsigned char a[32], b[32];
	ssize_t na = getrandom(a, sizeof(a), 0);
	ssize_t nb = getrandom(b, sizeof(b), 0);
	int ones = popcount_bytes(a, sizeof(a));
	int fail = 0;

	printf("random: getrandom returned 32 bytes %s\n",
	       na == 32 && nb == 32 ? "ok" : "FAILED");
	fail += !(na == 32 && nb == 32);

	printf("random: two draws differ %s\n",
	       memcmp(a, b, sizeof(a)) != 0 ? "ok" : "FAILED");
	fail += !(memcmp(a, b, sizeof(a)) != 0);

	/* 256 bits: a fair source gives about 128 ones; all-zero or all-one
	 * output would be far outside this range. */
	printf("random: bits are not constant %s\n",
	       ones > 64 && ones < 192 ? "ok" : "FAILED");
	fail += !(ones > 64 && ones < 192);

	printf("random: %s\n", fail ? "FAILED" : "all checks passed");
	return fail ? 1 : 0;
}
