// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * io.c - block operations on an NVMe namespace.
 *
 * Caller buffers are ordinary kernel memory and need not be physically
 * contiguous, so every transfer goes through the controller's bounce buffer.
 * A transfer of up to NVME_BOUNCE_PAGES pages is one command: one or two
 * pages go in PRP1 and PRP2, more go through the PRP list page.
 */
#include <ulx/kernel.h>
#include "nvme.h"

#define PAGE 4096u

/* One read or write of nsectors (at most the bounce buffer) from the bounce. */
int nvme_rw(struct nvme_ctrl *c, uint8_t op, uint64_t lba, uint32_t nsectors)
{
	uint64_t bytes = (uint64_t)nsectors * c->sector_size;
	uint64_t pages = (bytes + PAGE - 1) / PAGE;
	struct nvme_sqe sqe = { 0 };

	if (pages == 2)
		sqe.prp2 = c->bounce_pa + PAGE;
	else if (pages > 2) {
		for (uint64_t i = 1; i < pages; i++)
			c->prp_list[i - 1] = c->bounce_pa + i * PAGE;
		sqe.prp2 = c->prp_list_pa;
	}
	sqe.cdw0 = op;
	sqe.nsid = c->nsid;
	sqe.prp1 = c->bounce_pa;
	sqe.cdw10 = (uint32_t)lba;
	sqe.cdw11 = (uint32_t)(lba >> 32);
	sqe.cdw12 = (nsectors - 1) & 0xffff;	/* zero-based count */
	return nvme_submit(c, &c->io, &sqe, NULL);
}

/* How many sectors fit in one command's bounce buffer. */
static uint32_t chunk_sectors(const struct nvme_ctrl *c, uint32_t left)
{
	uint32_t max = (NVME_BOUNCE_PAGES * PAGE) / c->sector_size;

	return left < max ? left : max;
}

static int nvme_block_read(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, void *buf)
{
	struct nvme_ctrl *c = dev->priv;
	uint8_t *out = buf;

	while (count) {
		uint32_t n = chunk_sectors(c, count);
		size_t bytes = (size_t)n * c->sector_size;
		int rc = nvme_rw(c, NVME_OP_READ, lba, n);

		if (rc < 0)
			return rc;
		memcpy(out, c->bounce, bytes);
		lba += n;
		count -= n;
		out += bytes;
	}
	return 0;
}

static int nvme_block_write(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, const void *buf)
{
	struct nvme_ctrl *c = dev->priv;
	const uint8_t *in = buf;

	while (count) {
		uint32_t n = chunk_sectors(c, count);
		size_t bytes = (size_t)n * c->sector_size;
		int rc;

		memcpy(c->bounce, in, bytes);
		rc = nvme_rw(c, NVME_OP_WRITE, lba, n);
		if (rc < 0)
			return rc;
		lba += n;
		count -= n;
		in += bytes;
	}
	return 0;
}

static int nvme_block_flush(struct ulx_block_dev *dev)
{
	struct nvme_ctrl *c = dev->priv;
	struct nvme_sqe sqe = { 0 };

	sqe.cdw0 = NVME_OP_FLUSH;
	sqe.nsid = c->nsid;
	return nvme_submit(c, &c->io, &sqe, NULL);
}

static const struct ulx_block_ops nvme_ops = {
	.read = nvme_block_read,
	.write = nvme_block_write,
	.flush = nvme_block_flush,
};

int nvme_block_register(struct nvme_ctrl *c, const char *name)
{
	c->blk.sector_size = c->sector_size;
	c->blk.sectors = c->sectors;
	c->blk.ops = &nvme_ops;
	c->blk.priv = c;
	memset(c->blk.name, 0, sizeof(c->blk.name));
	strncpy(c->blk.name, name, sizeof(c->blk.name) - 1);
	return ulx_block_register(&c->blk);
}
