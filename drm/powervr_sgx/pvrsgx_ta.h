/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright © 2026 Joseph Telaak */

#ifndef PVRSGX_TA_H
#define PVRSGX_TA_H

#include <linux/types.h>

struct pvrsgx_device;
struct pvrsgx_job;
struct pvrsgx_kobj;
struct pvrsgx_pb;

/*
 * A transfer job's TA pass (sgx544-a31.md, "Driver integration plan", step 4b):
 * every structure the TA writes and the 3D reads after it that the kernel owns,
 * sized from the command's tile range. The client supplies its VDM control
 * stream and the region array the TA marks and the 3D walks. NULL on a job that
 * named no TA extension.
 */
struct pvrsgx_ta_ctx {
	/** @pb: The device's parameter buffer, the TA's PB and free list. */
	struct pvrsgx_pb *pb;
	/** @first, @last: The PB's free-list page indices, for the DPM's load. */
	u32 first, last;
	/** @state: The DPM state page, 0x062c. */
	struct pvrsgx_kobj *state;
	/** @tail: The tail pointers, 0x0220. */
	struct pvrsgx_kobj *tail;
	/** @sent: The job reached the GPU: its objects wait for it, not for now. */
	bool sent;
};

/* At submit: the TA's context, or -EOPNOTSUPP when the core has no TA pass. */
int pvrsgx_ta_job_init(struct pvrsgx_job *job);
/* At the job's release: the TA's objects, after the job has finished. */
void pvrsgx_ta_job_fini(struct pvrsgx_job *job);
/*
 * The DPM's free-list counters, which the TA's pass and the bring-up probe's
 * hand-over (probe_xfer_regs 0x10200) both read.
 */
#define SGX544_TA_DPM_FREE_LIST		0x0618	/* the free list's address */
#define SGX544_TA_DPM_HEAD		0x0700	/* the free list's head page */
#define SGX544_TA_DPM_PREV		0x0710	/* the page before it, low half */
#define SGX544_TA_DPM_TAKEN		0x0724	/* pages taken, high half */
#define SGX544_TA_DPM_TAKEN2		0x072c	/* pages taken, low half */
/*
 * A page number's field in those words: the low page at b0-15, the one above
 * it at b16-31 (the free list's first and last, the free list's last and its
 * predecessor, the pages taken).
 */
#define SGX544_TA_PAGE_LOW_MASK		GENMASK(15, 0)
#define SGX544_TA_PAGE_HIGH_MASK	GENMASK(31, 16)
#define SGX544_TA_PAGE_HIGH_BIT		16
#define SGX544_TA_PAGE_SHIFT		16	/* a page number's shift in those */
/* The second page number of "pages taken" keeps the 11 bits its high half had. */
#define SGX544_TA_TAKEN_LOW_SHIFT	16	/* the high half of the pages taken, unshifted */
#define SGX544_TA_TAKEN_FIELD_BITS	11

/*
 * 0x0248's two sides: pixels minus one, the width at b0, the height at b8 (the
 * working render's 64x64 target reads 0x3f03f). The width's field's end is not
 * known, so it is ORed in, not filled.
 */
#define SGX544_TA_SCREEN_WIDTH_SHIFT	0	/* pixels minus one */
#define SGX544_TA_SCREEN_HEIGHT_SHIFT	8
/* The 3D command's te_screen (pvrsgx_render.c): the last tile's x at b0-11, y above it. */
#define SGX544_TA_TE_SCREEN_Y_SHIFT	12

/* The TA's registers, its kick and waits, then the hand-over to the 3D. */
/*
 * -ETIMEDOUT when a wait never arrived: nothing after it runs, so the 3D never
 * starts on a half-made free list. The caller fails the job and resets.
 */
int pvrsgx_ta_setup(struct pvrsgx_job *job);
/*
 * The 3D's free list from the TA's live counters, as the SGX545's 3D start does:
 * @base is the free list's head, or 0 to read 0x0618. The probe's hand-over and
 * the TA pass share it.
 */
void pvrsgx_ta_handover(struct pvrsgx_device *sdev, u32 base);
/*
 * Wait up to 10 ms for every bit of @mask in @reg, then clear them through the
 * register's own host clear. Returns what was read; the caller logs it.
 */
u32 pvrsgx_ta_wait(struct pvrsgx_device *sdev, u32 reg, u32 mask);

#endif /* PVRSGX_TA_H */