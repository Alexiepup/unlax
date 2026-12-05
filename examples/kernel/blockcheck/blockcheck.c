// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * blockcheck.c - a kernel driver that exercises the block API at boot.
 *
 * It is a consumer, not a driver.  It checks two things:
 *
 *   nvme0     the whole disk: a pattern longer than one NVMe command, written,
 *             flushed, read back and compared, with a request past the end
 *             refused.
 *   nvme1p6   a logical MBR partition: the same round trip, which must land at
 *             the partition's offset on the disk.  The host verifies that.
 *
 * Each test writes an ASCII marker at the start of its pattern, so the host can
 * confirm where the data landed.
 */
#include <ulx/kernel.h>
#include <ulx/abi.h>
#include <ulx/module.h>

#define WHOLE_LBA     4096     /* on nvme0: between its partitions */
#define WHOLE_SECTORS 300      /* more than one 128 KiB command */
#define WHOLE_MARK    "unlax blockcheck\n"
#define PART_SECTORS  8
#define PART_MARK     "unlax partition check\n"

static uint8_t guard[4096];   /* a sector, for requests that must fail */

static uint8_t pattern(uint64_t i)
{
	return (uint8_t)(i * 31 + (i >> 9) * 17 + 5);
}

/* Write a pattern at lba, flush, read it back, compare.  0 on success. */
static int round_trip(struct ulx_block_dev *dev, uint64_t lba, uint32_t sectors,
		      const char *marker)
{
	size_t bytes = (size_t)sectors * dev->sector_size;
	uint32_t pages = (uint32_t)((bytes + 4095) / 4096);
	uint8_t *buf = ulx_alloc_pages(pages);
	uint8_t *back = ulx_alloc_pages(pages);
	size_t mlen = strlen(marker);
	int rc;

	if (!buf || !back) {
		kwarn("blockcheck: out of memory\n");
		return -1;
	}
	for (size_t i = 0; i < bytes; i++)
		buf[i] = pattern(i);
	memcpy(buf, marker, mlen);

	if ((rc = ulx_block_write(dev, lba, sectors, buf)) < 0 ||
	    (rc = ulx_block_flush(dev)) < 0 ||
	    (rc = ulx_block_read(dev, lba, sectors, back)) < 0) {
		kwarn("blockcheck: %s I/O failed (%d)\n", dev->name, rc);
		return -1;
	}
	for (size_t i = 0; i < bytes; i++) {
		if (back[i] != buf[i]) {
			kwarn("blockcheck: %s data mismatch at byte %lu\n", dev->name,
			      (unsigned long)i);
			return -1;
		}
	}
	return 0;
}

static int blockcheck_init(void)
{
	struct ulx_block_dev *disk = ulx_block_lookup("nvme0");
	struct ulx_block_dev *part = ulx_block_lookup("nvme1p6");

	if (disk) {
		if (round_trip(disk, WHOLE_LBA, WHOLE_SECTORS, WHOLE_MARK) < 0)
			return 0;
		/* A request past the end must be refused, not sent to the driver. */
		if (ulx_block_read(disk, disk->sectors, 1, guard) != ULX_EINVAL) {
			kwarn("blockcheck: request past the end of %s was not refused\n", disk->name);
			return 0;
		}
		kinfo("blockcheck: %s round trip ok (%u sectors, bounds checked)\n",
		      disk->name, WHOLE_SECTORS);
	} else {
		kwarn("blockcheck: no nvme0 to test\n");
	}

	if (part) {
		if (round_trip(part, 0, PART_SECTORS, PART_MARK) < 0)
			return 0;
		if (ulx_block_read(part, part->sectors, 1, guard) != ULX_EINVAL) {
			kwarn("blockcheck: request past the end of %s was not refused\n", part->name);
			return 0;
		}
		kinfo("blockcheck: %s round trip ok (%u sectors, bounds checked)\n",
		      part->name, PART_SECTORS);
	} else {
		kwarn("blockcheck: no nvme1p6 to test\n");
	}
	return 0;
}

ULX_MODULE(ULX_DRIVER, "blockcheck", blockcheck_init, NULL);
