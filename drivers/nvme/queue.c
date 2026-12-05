// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * queue.c - submission and completion queues.
 *
 * A queue is one page of submission entries and one of completions, both
 * physically contiguous so the controller can read and write them.  The
 * driver rings the tail doorbell, then polls the completion queue for the
 * entry whose phase bit has flipped.  No interrupts are used.
 */
#include <ulx/kernel.h>
#include "nvme.h"

int nvme_queue_init(struct nvme_ctrl *c, struct nvme_queue *q, uint16_t qid, uint16_t entries)
{
	uint32_t stride = 4u << c->dstrd;

	q->qid = qid;
	q->entries = entries;
	q->sq = ulx_alloc_pages(1);
	q->cq = ulx_alloc_pages(1);
	if (!q->sq || !q->cq)
		return ULX_ENOMEM;
	q->sq_pa = VIRT_TO_PHYS(q->sq);
	q->cq_pa = VIRT_TO_PHYS(q->cq);
	q->sq_db = (volatile uint32_t *)(c->regs + NVME_DBS + (2u * qid) * stride);
	q->cq_db = (volatile uint32_t *)(c->regs + NVME_DBS + (2u * qid + 1) * stride);
	q->sq_tail = 0;
	q->cq_head = 0;
	q->phase = 1;
	q->next_cid = 0;
	return 0;
}

/* Submit one command and wait for its completion.  The command id is set
 * here; the caller's cdw0 only carries the opcode. */
int nvme_submit(struct nvme_ctrl *c, struct nvme_queue *q,
		const struct nvme_sqe *cmd, uint32_t *result)
{
	struct nvme_sqe sqe = *cmd;
	uint16_t cid = q->next_cid++;
	volatile struct nvme_cqe *e;

	sqe.cdw0 = (sqe.cdw0 & 0xffffu) | ((uint32_t)cid << 16);
	q->sq[q->sq_tail] = sqe;
	q->sq_tail = (q->sq_tail + 1) % q->entries;
	__asm__ volatile("" ::: "memory");	/* entry is written before the doorbell */
	*q->sq_db = q->sq_tail;

	for (uint32_t spin = 0; ; spin++) {
		uint16_t status;

		e = &q->cq[q->cq_head];
		status = e->status;
		if ((status & 1) == q->phase)
			break;
		if (spin == NVME_POLL_LIMIT) {
			kwarn("nvme%u: queue %u timed out (opcode 0x%02x)\n",
			      c->index, q->qid, sqe.cdw0 & 0xff);
			return ULX_EIO;
		}
		__asm__ volatile("pause");
	}

	{
		uint16_t status = e->status;
		uint16_t got_cid = e->cid;
		uint32_t res = e->result;
		unsigned sc = (status >> 1) & 0xff;
		unsigned sct = (status >> 9) & 7;

		q->cq_head = (q->cq_head + 1) % q->entries;
		if (q->cq_head == 0)
			q->phase ^= 1;
		*q->cq_db = q->cq_head;

		if (got_cid != cid) {
			kwarn("nvme%u: completion for command %u, expected %u\n",
			      c->index, got_cid, cid);
			return ULX_EIO;
		}
		if (sc || sct) {
			kwarn("nvme%u: command 0x%02x failed (type %u, code 0x%02x)\n",
			      c->index, sqe.cdw0 & 0xff, sct, sc);
			return ULX_EIO;
		}
		if (result)
			*result = res;
	}
	return 0;
}
