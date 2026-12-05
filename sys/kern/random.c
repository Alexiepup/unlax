// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * random.c - random bytes for the kernel and its bolts.
 *
 * The generator is ChaCha20 used in the "fast key erasure" form.  Each
 * block is computed from the current key and a counter; its first 32 bytes
 * become the next key, and its last 32 bytes are the output.  The old key
 * is overwritten, so a later state reveals nothing about earlier output.
 *
 * Entropy comes from three places, strongest first:
 *   - RDSEED, the CPU's entropy source (CPUID leaf 7, EBX bit 18);
 *   - RDRAND, the CPU's deterministic generator (CPUID leaf 1, ECX bit 30),
 *     used when RDSEED is missing;
 *   - the timestamp counter, sampled when the key is seeded and again on
 *     every request.  Timing jitter is weak on its own; it only ever adds
 *     to the key, so the output is no less random than the seed.
 *
 * With no hardware source the seed is the timing jitter alone, and the boot
 * log says so.  Nothing here is audited; it is a clean, simple design
 * written for this kernel, not a certified generator.
 */
#include <ulx/kernel.h>
#include <ulx/module.h>
#include "kern.h"

static uint8_t key[32];
static uint64_t counter;

static inline uint64_t rdtsc(void)
{
	uint32_t lo, hi;

	__asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
	return ((uint64_t)hi << 32) | lo;
}

static inline void cpuid(uint32_t leaf, uint32_t sub,
			 uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
	__asm__ volatile("cpuid"
			 : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
			 : "a"(leaf), "c"(sub));
}

static int cpu_has_rdrand(void)
{
	uint32_t a, b, c, d;

	cpuid(0, 0, &a, &b, &c, &d);
	if (a < 1)
		return 0;
	cpuid(1, 0, &a, &b, &c, &d);
	return (c >> 30) & 1;
}

static int cpu_has_rdseed(void)
{
	uint32_t a, b, c, d;

	cpuid(0, 0, &a, &b, &c, &d);
	if (a < 7)
		return 0;
	cpuid(7, 0, &a, &b, &c, &d);
	return (b >> 18) & 1;
}

/* One 64-bit value from the hardware.  A failed read sets CF to 0, and the
 * CPU says to try again; a few tries clear a busy moment. */
static int hw_word(int seed, uint64_t *out)
{
	for (int tries = 0; tries < 64; tries++) {
		uint64_t v;
		unsigned char ok;

		if (seed)
			__asm__ volatile("rdseed %0; setc %1" : "=r"(v), "=qm"(ok));
		else
			__asm__ volatile("rdrand %0; setc %1" : "=r"(v), "=qm"(ok));
		if (ok) {
			*out = v;
			return 0;
		}
	}
	return -1;
}

/* Fill 32 bytes from the hardware, or fail. */
static int hw_key(int seed, uint8_t out[32])
{
	for (int i = 0; i < 4; i++) {
		uint64_t v;

		if (hw_word(seed, &v) < 0)
			return -1;
		memcpy(out + 8 * i, &v, 8);
	}
	return 0;
}

static void xor_timing(uint8_t *dst, size_t n)
{
	uint64_t t = rdtsc();

	for (size_t i = 0; i < n; i++)
		dst[i] ^= (uint8_t)(t >> (8 * (i % 8)));
}

#define ROTL(v, n) (((v) << (n)) | ((v) >> (32 - (n))))
#define QR(a, b, c, d)                       \
	do {                                 \
		a += b; d ^= a; d = ROTL(d, 16); \
		c += d; b ^= c; b = ROTL(b, 12); \
		a += b; d ^= a; d = ROTL(d, 8);  \
		c += d; b ^= c; b = ROTL(b, 7);  \
	} while (0)

/* One ChaCha20 block: 64 bytes from the key and the counter. */
static void chacha20(const uint8_t k[32], uint64_t ctr, uint8_t out[64])
{
	uint32_t s[16], x[16];

	s[0] = 0x61707865; s[1] = 0x3320646e;      /* "expand 32-byte k" */
	s[2] = 0x79622d32; s[3] = 0x6b206574;
	memcpy(&s[4], k, 32);                      /* x86_64 is little-endian */
	s[12] = (uint32_t)ctr;
	s[13] = (uint32_t)(ctr >> 32);
	s[14] = 0;
	s[15] = 0;
	memcpy(x, s, sizeof(x));
	for (int i = 0; i < 10; i++) {
		QR(x[0], x[4], x[8], x[12]);
		QR(x[1], x[5], x[9], x[13]);
		QR(x[2], x[6], x[10], x[14]);
		QR(x[3], x[7], x[11], x[15]);
		QR(x[0], x[5], x[10], x[15]);
		QR(x[1], x[6], x[11], x[12]);
		QR(x[2], x[7], x[8], x[13]);
		QR(x[3], x[4], x[9], x[14]);
	}
	for (int i = 0; i < 16; i++) {
		uint32_t w = x[i] + s[i];

		memcpy(out + 4 * i, &w, 4);
	}
}

void ulx_random_init(void)
{
	uint8_t seed[32];

	if (cpu_has_rdseed() && hw_key(1, seed) == 0) {
		kinfo("random: seeded from RDSEED\n");
	} else if (cpu_has_rdrand() && hw_key(0, seed) == 0) {
		kinfo("random: seeded from RDRAND\n");
	} else {
		memset(seed, 0, sizeof(seed));
		kwarn("random: no hardware entropy; seeded from timing alone\n");
	}
	memcpy(key, seed, sizeof(key));
	xor_timing(key, sizeof(key));
	memset(seed, 0, sizeof(seed));
	counter = 0;
}

/* Fill buf with len random bytes.  Always succeeds once the generator is
 * seeded by ulx_random_init, which the kernel calls at boot. */
int ulx_random_bytes(void *buf, size_t len)
{
	uint8_t *out = buf;
	uint8_t block[64];

	while (len) {
		size_t n = len < 32 ? len : 32;

		xor_timing(key, sizeof(key));      /* fold in jitter each block */
		chacha20(key, counter++, block);
		memcpy(key, block, 32);            /* the next key: old one is gone */
		memcpy(out, block + 32, n);        /* output: the other half */
		out += n;
		len -= n;
	}
	memset(block, 0, sizeof(block));
	return 0;
}
