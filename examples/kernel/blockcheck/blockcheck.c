// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * blockcheck.c - a kernel driver that exercises the block API at boot.
 *
 * It is a consumer, not a driver: it looks up nvme0, writes a pattern that
 * is longer than one NVMe command can carry, flushes, reads it back and
 * compares.  It also checks that a request past the end of the device is
 * refused.  The first bytes of the pattern are an ASCII marker, so the host
 * can confirm the write reached the disk image.
 */
#include <ulx/kernel.h>
#include <ulx/abi.h>
#include <ulx/module.h>

#define CHECK_LBA     4096
#define CHECK_SECTORS 300      /* more than one 128 KiB command */
#define MARKER        "unlax blockcheck\n"

static uint8_t pattern(uint64_t i)
{
	return (uint8_t)(i * 31 + (i >> 9) * 17 + 5);
}

static int blockcheck_init(void)
{
	struct ulx_block_dev *dev = ulx_block_lookup("nvme0");
	uint32_t ss, pages;
	size_t bytes;
	uint8_t *buf, *back;
	int rc;

	if (!dev) {
		kwarn("blockcheck: no nvme0 to test\n");
		return 0;
	}
	ss = dev->sector_size;
	bytes = (size_t)CHECK_SECTORS * ss;
	pages = (uint32_t)((bytes + 4095) / 4096);
	buf = ulx_alloc_pages(pages);
	back = ulx_alloc_pages(pages);
	if (!buf || !back) {
		kwarn("blockcheck: out of memory\n");
		return 0;
	}

	for (size_t i = 0; i < bytes; i++)
		buf[i] = pattern(i);
	memcpy(buf, MARKER, sizeof(MARKER) - 1);

	rc = ulx_block_write(dev, CHECK_LBA, CHECK_SECTORS, buf);
	if (rc < 0) {
		kwarn("blockcheck: write failed (%d)\n", rc);
		return 0;
	}
	if (ulx_block_flush(dev) < 0) {
		kwarn("blockcheck: flush failed\n");
		return 0;
	}
	rc = ulx_block_read(dev, CHECK_LBA, CHECK_SECTORS, back);
	if (rc < 0) {
		kwarn("blockcheck: read failed (%d)\n", rc);
		return 0;
	}
	for (size_t i = 0; i < bytes; i++) {
		if (back[i] != buf[i]) {
			kwarn("blockcheck: %s data mismatch at byte %lu\n", dev->name,
			      (unsigned long)i);
			return 0;
		}
	}

	/* A request past the end must be refused, not sent to the driver. */
	if (ulx_block_read(dev, dev->sectors, 1, back) != ULX_EINVAL) {
		kwarn("blockcheck: request past the end was not refused\n");
		return 0;
	}

	kinfo("blockcheck: %s round trip ok (%u sectors, bounds checked)\n",
	      dev->name, CHECK_SECTORS);
	return 0;
}

ULX_MODULE(ULX_DRIVER, "blockcheck", blockcheck_init, NULL);
