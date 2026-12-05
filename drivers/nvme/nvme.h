/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * nvme.h - an NVMe host driver: internal definitions.
 *
 * Built from NVM Express 1.4.  Only what the driver uses is defined here.
 * Commands are synchronous: one is submitted, the driver polls its
 * completion queue, then the next starts.  Interrupts are masked.
 */
#ifndef NVME_H
#define NVME_H

#include <ulx/kernel.h>
#include <ulx/abi.h>
#include <ulx/module.h>

/* ---- controller registers (BAR0) ---- */
#define NVME_CAP      0x00    /* 64-bit */
#define NVME_CC       0x14
#define NVME_CSTS     0x1c
#define NVME_INTMS    0x0c
#define NVME_AQA      0x24
#define NVME_ASQ      0x28    /* 64-bit */
#define NVME_ACQ      0x30    /* 64-bit */
#define NVME_DBS      0x1000  /* first doorbell */

#define CC_EN         (1u << 0)
#define CC_IOSQES(n)  ((uint32_t)(n) << 16)   /* 2^n bytes per SQ entry */
#define CC_IOCQES(n)  ((uint32_t)(n) << 20)   /* 2^n bytes per CQ entry */
#define CSTS_RDY      (1u << 0)
#define CSTS_CFS      (1u << 1)

/* ---- commands ---- */
#define NVME_OP_FLUSH      0x00
#define NVME_OP_WRITE      0x01
#define NVME_OP_READ       0x02
#define NVME_OP_CREATE_SQ  0x01   /* admin */
#define NVME_OP_CREATE_CQ  0x05   /* admin */
#define NVME_OP_IDENTIFY   0x06   /* admin */

struct nvme_sqe {                  /* submission entry: 64 bytes */
	uint32_t cdw0;             /* opcode, flags, command id */
	uint32_t nsid;
	uint64_t rsvd;
	uint64_t mptr;
	uint64_t prp1, prp2;
	uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
};

struct nvme_cqe {                  /* completion entry: 16 bytes */
	uint32_t result;
	uint32_t rsvd;
	uint16_t sq_head;
	uint16_t sq_id;
	uint16_t cid;
	uint16_t status;           /* bit 0 phase, bits 1..8 SC, 9..11 SCT */
};

_Static_assert(sizeof(struct nvme_sqe) == 64, "SQE must be 64 bytes");
_Static_assert(sizeof(struct nvme_cqe) == 16, "CQE must be 16 bytes");

struct nvme_queue {
	uint16_t qid;
	uint16_t entries;          /* at most one page of entries */
	struct nvme_sqe *sq;       /* direct-mapped, physically contiguous */
	struct nvme_cqe *cq;
	uint64_t sq_pa, cq_pa;
	volatile uint32_t *sq_db;  /* tail doorbell */
	volatile uint32_t *cq_db;  /* head doorbell */
	uint16_t sq_tail, cq_head;
	uint16_t phase;            /* the phase bit a new completion carries */
	uint16_t next_cid;
};

#define NVME_MAX_CTRLS    4
#define NVME_BOUNCE_PAGES 32          /* 128 KiB per data command */
#define NVME_POLL_LIMIT   50000000u   /* spins before a command times out */

struct nvme_ctrl {
	unsigned index;
	volatile uint8_t *regs;    /* BAR0 */
	uint32_t dstrd;            /* doorbell stride, from CAP */
	uint32_t nsid;             /* the namespace we use (1) */
	uint32_t sector_size;
	uint64_t sectors;
	char     model[41];

	struct nvme_queue admin;
	struct nvme_queue io;

	uint8_t  *bounce;          /* DMA buffer for data, NVME_BOUNCE_PAGES */
	uint64_t  bounce_pa;
	uint64_t *prp_list;        /* one page: PRP entries for large transfers */
	uint64_t  prp_list_pa;

	struct ulx_block_dev blk;
};

static inline uint32_t nvme_rd32(const struct nvme_ctrl *c, unsigned off)
{
	return *(volatile uint32_t *)(c->regs + off);
}

static inline void nvme_wr32(struct nvme_ctrl *c, unsigned off, uint32_t v)
{
	*(volatile uint32_t *)(c->regs + off) = v;
}

static inline void nvme_wr64(struct nvme_ctrl *c, unsigned off, uint64_t v)
{
	nvme_wr32(c, off, (uint32_t)v);
	nvme_wr32(c, off + 4, (uint32_t)(v >> 32));
}

/* queue.c */
int nvme_queue_init(struct nvme_ctrl *c, struct nvme_queue *q, uint16_t qid, uint16_t entries);
int nvme_submit(struct nvme_ctrl *c, struct nvme_queue *q,
		const struct nvme_sqe *cmd, uint32_t *result);

/* io.c */
int nvme_block_register(struct nvme_ctrl *c, const char *name);
int nvme_rw(struct nvme_ctrl *c, uint8_t op, uint64_t lba, uint32_t nsectors);

#endif
