// SPDX-License-Identifier: GPL-2.0-or-later
/* test_crc32c.c - known-answer tests for CRC32C. */
#include <laxfs/crc32c.h>
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...) do { \
	if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
		fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } \
} while (0)

int main(void)
{
	static const char check[] = "123456789";
	uint8_t zeros[32] = {0};
	uint8_t ones[32];
	uint32_t crc;

	memset(ones, 0xff, sizeof(ones));

	/* RFC 3720 (iSCSI) and the CRC catalogue check value. */
	CHECK(laxfs_crc32c(check, 9) == 0xe3069283u, "check value: %08x", laxfs_crc32c(check, 9));
	CHECK(laxfs_crc32c(zeros, 32) == 0x8a9136aau, "32 zeros: %08x", laxfs_crc32c(zeros, 32));
	CHECK(laxfs_crc32c(ones, 32) == 0x62a8ab43u, "32 ones: %08x", laxfs_crc32c(ones, 32));
	CHECK(laxfs_crc32c(check, 0) == 0u, "empty input");

	/* Streaming gives the same answer however the input is split. */
	crc = 0xffffffffu;
	crc = laxfs_crc32c_update(crc, check, 4);
	crc = laxfs_crc32c_update(crc, check + 4, 5);
	CHECK((crc ^ 0xffffffffu) == 0xe3069283u, "streamed: %08x", crc ^ 0xffffffffu);

	if (failures) {
		fprintf(stderr, "crc32c: %d failure(s)\n", failures);
		return 1;
	}
	printf("crc32c: ok\n");
	return 0;
}
