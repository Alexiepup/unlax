// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * nvme.c - NVMe controller bring-up and the driver's module entry point.
 *
 * The driver finds every NVM Express controller (class 01, subclass 08,
 * prog-if 02), resets it, sets up one admin queue and one I/O queue,
 * identifies namespace 1, and registers it as a block device named nvme0,
 * nvme1, and so on.
 */
#include <ulx/kernel.h>
#include <ulx/module.h>
#include "nvme.h"

#define PCI_CLASS_STORAGE  0x01
#define PCI_SUBCLASS_NVM   0x08
#define PCI_PROGIF_NVME    0x02

#define ADMIN_ENTRIES 32
#define IO_ENTRIES    64

static struct nvme_ctrl ctrls[NVME_MAX_CTRLS];
static unsigned nctrl;

/* Wait until CSTS & mask == want.  Returns 0, or ULX_EIO on timeout or fatal. */
static int wait_csts(struct nvme_ctrl *c, uint32_t mask, uint32_t want)
{
	for (uint32_t spin = 0; spin < NVME_POLL_LIMIT; spin++) {
		uint32_t csts = nvme_rd32(c, NVME_CSTS);

		if (csts & CSTS_CFS)
			return ULX_EIO;
		if ((csts & mask) == want)
			return 0;
		__asm__ volatile("pause");
	}
	return ULX_EIO;
}

static int admin_cmd(struct nvme_ctrl *c, uint8_t op, const struct nvme_sqe *proto,
		     uint32_t *result)
{
	struct nvme_sqe sqe = *proto;

	sqe.cdw0 = op;
	return nvme_submit(c, &c->admin, &sqe, result);
}

/* Identify (CNS 1 = controller, 0 = namespace) into a scratch page. */
static int identify(struct nvme_ctrl *c, uint32_t nsid, uint32_t cns, void *page)
{
	struct nvme_sqe sqe = { 0 };

	sqe.nsid = nsid;
	sqe.prp1 = VIRT_TO_PHYS(page);
	sqe.cdw10 = cns;
	return admin_cmd(c, NVME_OP_IDENTIFY, &sqe, NULL);
}

static void copy_model(struct nvme_ctrl *c, const uint8_t *id)
{
	size_t n = 40;

	memcpy(c->model, id + 24, n);
	c->model[n] = '\0';
	while (n > 0 && c->model[n - 1] == ' ')
		c->model[--n] = '\0';
}

static uint64_t le64(const uint8_t *p)
{
	uint64_t v = 0;

	for (int i = 7; i >= 0; i--)
		v = (v << 8) | p[i];
	return v;
}

static uint32_t le32(const uint8_t *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int bring_up(struct nvme_ctrl *c, const struct ulx_pci_dev *pd)
{
	uint64_t cap;
	uint32_t mqes, aqa, cc;
	uint8_t *id;
	uint8_t flbas;
	uint32_t lbaf;
	unsigned lbads;
	struct nvme_sqe sqe;

	ulx_pci_enable(pd);
	c->regs = ulx_pci_map_bar(pd, 0);
	if (!c->regs) {
		kwarn("nvme%u: BAR0 not mapped\n", c->index);
		return ULX_EIO;
	}
	cap = nvme_rd32(c, NVME_CAP) | ((uint64_t)nvme_rd32(c, NVME_CAP + 4) << 32);
	mqes = (uint32_t)(cap & 0xffff);
	c->dstrd = (uint32_t)((cap >> 32) & 0xf);
	if (((cap >> 48) & 0xf) != 0 || !((cap >> 37) & 1)) {
		kwarn("nvme%u: needs a page size or command set this driver lacks\n", c->index);
		return ULX_EIO;
	}

	/* Reset: disable, wait for not-ready, mask interrupts. */
	nvme_wr32(c, NVME_CC, nvme_rd32(c, NVME_CC) & ~CC_EN);
	if (wait_csts(c, CSTS_RDY, 0) < 0)
		return ULX_EIO;
	nvme_wr32(c, NVME_INTMS, 0xffffffffu);

	/* Admin queue, then enable the controller. */
	{
		uint16_t entries = mqes + 1 < ADMIN_ENTRIES ? mqes + 1 : ADMIN_ENTRIES;

		if (nvme_queue_init(c, &c->admin, 0, entries) < 0)
			return ULX_ENOMEM;
		aqa = ((uint32_t)(entries - 1) << 16) | (entries - 1);
		nvme_wr32(c, NVME_AQA, aqa);
		nvme_wr64(c, NVME_ASQ, c->admin.sq_pa);
		nvme_wr64(c, NVME_ACQ, c->admin.cq_pa);
	}
	cc = CC_EN | CC_IOSQES(6) | CC_IOCQES(4);	/* 64- and 16-byte entries, 4 KiB pages */
	nvme_wr32(c, NVME_CC, cc);
	if (wait_csts(c, CSTS_RDY, CSTS_RDY) < 0) {
		kwarn("nvme%u: controller did not become ready\n", c->index);
		return ULX_EIO;
	}

	/* Identify the controller and namespace 1. */
	id = ulx_alloc_pages(1);
	if (!id)
		return ULX_ENOMEM;
	if (identify(c, 0, 1, id) < 0)
		return ULX_EIO;
	copy_model(c, id);

	c->nsid = 1;
	if (identify(c, c->nsid, 0, id) < 0)
		return ULX_EIO;
	c->sectors = le64(id + 0);
	flbas = id[26] & 0x0f;
	lbaf = le32(id + 128 + 4 * flbas);
	lbads = (lbaf >> 16) & 0xff;
	if (c->sectors == 0 || lbads < 9 || lbads > 12) {
		kwarn("nvme%u: namespace 1 has no usable format\n", c->index);
		return ULX_EIO;
	}
	c->sector_size = 1u << lbads;

	/* One I/O queue pair: create the completion queue first, since the
	 * submission queue names it. */
	{
		uint16_t entries = mqes + 1 < IO_ENTRIES ? mqes + 1 : IO_ENTRIES;

		if (nvme_queue_init(c, &c->io, 1, entries) < 0)
			return ULX_ENOMEM;
		memset(&sqe, 0, sizeof(sqe));
		sqe.prp1 = c->io.cq_pa;
		sqe.cdw10 = ((uint32_t)(entries - 1) << 16) | c->io.qid;
		sqe.cdw11 = 0x1;			/* physically contiguous */
		if (admin_cmd(c, NVME_OP_CREATE_CQ, &sqe, NULL) < 0)
			return ULX_EIO;

		memset(&sqe, 0, sizeof(sqe));
		sqe.prp1 = c->io.sq_pa;
		sqe.cdw10 = ((uint32_t)(entries - 1) << 16) | c->io.qid;
		sqe.cdw11 = ((uint32_t)c->io.qid << 16) | 0x1;	/* bound to CQ 1 */
		if (admin_cmd(c, NVME_OP_CREATE_SQ, &sqe, NULL) < 0)
			return ULX_EIO;
	}

	/* DMA memory for data: physically contiguous pages, plus one PRP list page. */
	c->bounce = ulx_alloc_pages(NVME_BOUNCE_PAGES);
	c->prp_list = ulx_alloc_pages(1);
	if (!c->bounce || !c->prp_list)
		return ULX_ENOMEM;
	c->bounce_pa = VIRT_TO_PHYS(c->bounce);
	c->prp_list_pa = VIRT_TO_PHYS(c->prp_list);
	return 0;
}

static void make_name(char *buf, unsigned idx)
{
	memcpy(buf, "nvme", 4);
	buf[4] = '0' + idx;
	buf[5] = '\0';
}

static int nvme_init(void)
{
	struct ulx_pci_dev pd;

	for (unsigned i = 0; ulx_pci_find(PCI_CLASS_STORAGE, PCI_SUBCLASS_NVM,
					  PCI_PROGIF_NVME, i, &pd) == 0; i++) {
		struct nvme_ctrl *c;
		char name[ULX_BLOCK_NAME_MAX];

		if (nctrl == NVME_MAX_CTRLS) {
			kwarn("nvme: more controllers than the driver supports\n");
			break;
		}
		c = &ctrls[nctrl];
		c->index = nctrl;
		if (bring_up(c, &pd) < 0) {
			kwarn("nvme: controller at %02x:%02x.%u did not come up\n",
			      pd.bus, pd.dev, pd.func);
			continue;
		}
		make_name(name, nctrl);
		kinfo("%s: %s, %lu MiB in %lu sectors of %lu bytes\n", name, c->model,
		      (unsigned long)((c->sectors * c->sector_size) >> 20),
		      (unsigned long)c->sectors, (unsigned long)c->sector_size);
		if (nvme_block_register(c, name) < 0) {
			kwarn("nvme: could not register %s\n", name);
			continue;
		}
		nctrl++;
	}
	if (nctrl == 0)
		kinfo("nvme: no controller found\n");
	return 0;
}

ULX_MODULE(ULX_DRIVER, "nvme", nvme_init, NULL);
