// SPDX-License-Identifier: GPL-2.0-only
/* Copyright © 2026 Joseph Telaak */

/*
 * The SGX544's TA pass on the render path (sgx544-a31.md, "Driver integration
 * plan", step 4b): the kernel owns every structure the TA writes and the 3D
 * reads after it, and writes the TA's registers before the job's 3D set-up.
 *
 * The TA's PB is the device's parameter buffer. The DPM's free-list registers
 * are one set the microkernel does not switch between PBs, and the hand-over
 * gives the 3D the TA's live counters, so the two have to share one PB.
 */

#include <drm/drm_print.h>

#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/slab.h>

#include <uapi/drm/powervr_sgx_drm.h>

#include "pvrsgx_device.h"
#include "pvrsgx_job.h"
#include "pvrsgx_kobj.h"
#include "pvrsgx_regs.h"
#include "pvrsgx_render.h"
#include "pvrsgx_ta.h"
#include "pvrsgx_transfer.h"
#include "pvrsgx_vm.h"

/* The DPM's free-list load: the list, its page range, and the thresholds. */
#define SGX544_TA_DPM_FREE_LIST		0x0618	/* the free list's address */
#define SGX544_TA_DPM_FREE_RANGE	0x061c	/* last << 16 | first */
#define SGX544_TA_DPM_FREE_TAIL		0x0648	/* the last page's predecessor */
#define SGX544_TA_DPM_FREE_NEXT		0x0638	/* unused: the TA takes no page yet */
#define SGX544_TA_DPM_FREE_NEXT_NONE	0
#define SGX544_TA_DPM_TA_THRESH		0x0620	/* pages the TA may take */
#define SGX544_TA_DPM_ZLS_THRESH	0x0624	/* pages the ZLS may take */
#define SGX544_TA_DPM_PDS_THRESH	0x0628	/* pages the PDS may take */
#define SGX544_TA_DPM_THRESH_HIGH	BIT(16)	/* set on the PDS threshold only */
#define SGX544_TA_DPM_CTL		0x0614	/* the DPM's control */
#define SGX544_TA_DPM_CTL_LOAD		0x100	/* load the free list */
#define SGX544_TA_DPM_STATE_CTL		0x0664	/* the state machine's control */
#define SGX544_TA_DPM_STATE_LOAD	3	/* load the state */
#define SGX544_TA_DPM_FREE_CTL		0x0684	/* the free list's control */
#define SGX544_TA_DPM_FREE_LOAD		1	/* load the free list */
#define SGX544_TA_DPM_SLOT		0x0630	/* the state table's slot */
#define SGX544_TA_DPM_SLOT_RENDER	8	/* the render's slot, as a working render's */
#define SGX544_TA_DPM_STATE_PAGE	0x062c	/* the DPM state page */
#define SGX544_TA_DPM_CLEAR_A		0x0694	/* the state and control clear */
#define SGX544_TA_DPM_CLEAR_B		0x0698
#define SGX544_TA_DPM_CLEAR_RUN		2	/* run it */
#define SGX544_TA_STATE_BYTES		PAGE_SIZE	/* one page, as the blit's is */

/* The events a load or a pass ends on, and the waits for them. */
#define SGX544_TA_EVT_FREE_LOADED	BIT(0)	/* EVENT_STATUS2: the free list loaded */
#define SGX544_TA_EVT_HANDOVER_DONE	BIT(1)	/* EVENT_STATUS2: the 3D took the free list */
#define SGX544_TA_EVT_TA_FINISHED	BIT(13)	/* EVENT_STATUS: the TA finished */
#define SGX544_TA_EVT_CLEARED		0x240	/* EVENT_STATUS: the state and control cleared */
#define SGX544_TA_WAIT_US		10000	/* 10 ms, as the probe's waits are */
#define SGX544_TA_ERR_TIMEOUT		-ETIMEDOUT	/* a wait that never arrived */

/* The waits' names, for the log when one never arrives. */
#define SGX544_TA_WAIT_FREE_LIST	"free list load"
#define SGX544_TA_WAIT_CLEARED		"state clear"
#define SGX544_TA_WAIT_FINISHED		"TA finish"
#define SGX544_TA_WAIT_HANDOVER		"hand-over"

/* The tiling set, at the values a working render on this core was found to need. */
#define SGX544_TA_TILE_X		0x0204
#define SGX544_TA_TILE_Y		0x0208
#define SGX544_TA_TILE_Z		0x020c
#define SGX544_TA_TILE_WH		0x0210
#define SGX544_TA_TILE_FLAGS		0x0214
#define SGX544_TA_TILE_TA_FLAGS		0x0218
#define SGX544_TA_TILE_RGN		0x021c	/* the region headers */
#define SGX544_TA_TILE_TAIL		0x0220	/* the tail pointers */
#define SGX544_TA_TILE_VDM		0x0238	/* the VDM control stream */
#define SGX544_TA_TILE_MISC		0x023c
#define SGX544_TA_TILE_COLOR		0x0240
#define SGX544_TA_TILE_COLOR2		0x0244
#define SGX544_TA_TILE_SCREEN		0x0248	/* (tiles y - 1) << 12 | (tiles x - 1) */
#define SGX544_TA_TILE_SAMPLES		0x0250
#define SGX544_TA_TILE_SAMPLE_POS	0x0254
#define SGX544_TA_TILE_SAMPLE_CTL	0x0258
#define SGX544_TA_TILE_EVENT		0x0274
#define SGX544_TA_TILE_TAIL_CTL		0x029c
#define SGX544_TA_TILE_NONE		0
#define SGX544_TA_TILE_XY_RENDER	0x1004004	/* 0x0208 and 0x020c */
#define SGX544_TA_TILE_WH_RENDER	0x1001
#define SGX544_TA_TILE_FLAGS_RENDER	0x10
#define SGX544_TA_TILE_TA_FLAGS_RENDER	0x01400000
#define SGX544_TA_TILE_MISC_RENDER	0xa2
#define SGX544_TA_TILE_COLOR_CLEAR	0x358637bd	/* 0x0240 and 0x0244 */
#define SGX544_TA_TILE_SAMPLES_1	0x88
#define SGX544_TA_TILE_SAMPLE_POS_CENTER	0xc0000000
#define SGX544_TA_TILE_SAMPLE_CTL_RENDER	0x100000
#define SGX544_TA_TILE_EVENT_RENDER	0x10000
#define SGX544_TA_TILE_TAIL_CTL_ON	1
/*
 * The screen size, the working render's: the 64x64 target the TA pass is being
 * brought up on. It does not count tiles: that render's 2 x 2 tiles of 32 read
 * 0x0210 0x1001 and 0x0248 0x3f03f together (sgx544-a31.md, "The tiling set"),
 * and the kernel has the tile range but not the target's size.
 */
#define SGX544_TA_TILE_SCREEN_WORKING	0x3f03f

/* The TA's kick, and the 3D's free list from the TA's live counters. */
#define SGX544_TA_KICK		0x0200	/* starting the TA */
#define SGX544_TA_KICK_RUN	1
#define SGX544_TA_3D_FREE_LIST	0x0600
#define SGX544_TA_3D_FREE_HEAD	0x0604
#define SGX544_TA_3D_FREE_PREV	0x064c
#define SGX544_TA_3D_FREE_START	0x0660
#define SGX544_TA_3D_FREE_CTL	0x0664	/* 5 for the 3D, 3 for the TA's load */
#define SGX544_TA_3D_FREE_CTL_3D	5
#define SGX544_TA_3D_FREE_ON		0x0680	/* the free list's own control, for the 3D */
#define SGX544_TA_3D_FREE_ON_RUN	1
#define SGX544_TA_DPM_HEAD	0x0700	/* the free list's head page */
#define SGX544_TA_DPM_PREV		0x0710	/* the page before it */
#define SGX544_TA_DPM_TAKEN		0x0724	/* pages taken, high half */
#define SGX544_TA_DPM_TAKEN2		0x072c
#define SGX544_TA_PAGE_SHIFT		16

/* The tail pointers, sized from the tile range. */
#define SGX544_TA_TAIL_BYTES		4	/* one word per tail-pointer entry */

int pvrsgx_ta_job_init(struct pvrsgx_job *job)
{
	struct pvrsgx_device *sdev = job->ctx->sdev;
	struct pvrsgx_transfer_job *tj = &job->transfer;
	const struct drm_powervr_sgx_ext_sgx544_ta *e = &tj->xfer.sgx544_ta;
	struct pvrsgx_vm *vm = job->ctx->vm;
	struct pvrsgx_ta_ctx *ta;
	u32 tiles_x, tiles_y, big, m, err;

	if (sdev->family->core != 544 || !e->vdm_addr)
		return 0;	/* no TA: the transfer is a 3D-only render, as before */

	ta = kzalloc(sizeof(*ta), GFP_KERNEL);
	if (!ta)
		return -ENOMEM;
	job->transfer.ta = ta;

	/* The tiles of the render's surface, from the command's tile range. */
	tiles_x = tj->xfer.base.last_tile_x - tj->xfer.base.first_tile_x + 1;
	tiles_y = tj->xfer.base.last_tile_y - tj->xfer.base.first_tile_y + 1;
	/* The tail pointers are a square of the larger side, rounded up to a power of two. */
	m = max(tiles_x, tiles_y) - 1;
	for (big = 1; m; m >>= 1)
		big <<= 1;

	ta->pb = pvrsgx_pb_get(sdev, 0);
	if (IS_ERR(ta->pb)) {
		err = PTR_ERR(ta->pb);
		ta->pb = NULL;
		goto fail;
	}
	err = pvrsgx_pb_map(vm, ta->pb);
	if (err)
		goto fail;
	ta->first = ta->pb->first;
	ta->last = ta->pb->last;

	err = pvrsgx_kobj_new(sdev, &ta->state, PVRSGX_KRANGE_TADATA, SGX544_TA_STATE_BYTES, 0, vm);
	err = err ?: pvrsgx_kobj_new(sdev, &ta->tail, PVRSGX_KRANGE_TADATA,
				     big * big * SGX544_TA_TAIL_BYTES, 0, vm);
	if (err)
		goto fail;

	return 0;

fail:
	pvrsgx_ta_job_fini(job);
	return err;
}

void pvrsgx_ta_job_fini(struct pvrsgx_job *job)
{
	struct pvrsgx_device *sdev = job->ctx->sdev;
	struct pvrsgx_ta_ctx *ta = job->transfer.ta;

	if (!ta)
		return;
	/* Never sent to the GPU: freed now. Sent: after the job has finished. */
	pvrsgx_kobj_drop_sent(sdev, &ta->tail, ta->sent);
	pvrsgx_kobj_drop_sent(sdev, &ta->state, ta->sent);
	if (ta->pb) {
		pvrsgx_pb_put(ta->pb);
		ta->pb = NULL;
	}
	kfree(ta);
	job->transfer.ta = NULL;
}

/* Wait for every bit of @mask, then clear them; what was read, for the caller's log. */
u32 pvrsgx_ta_wait(struct pvrsgx_device *sdev, u32 reg, u32 mask)
{
	u32 clr = reg == SGX_CR_EVENT_STATUS2 ? SGX_CR_EVENT_HOST_CLEAR2 : SGX_CR_EVENT_HOST_CLEAR;
	u32 st;

	read_poll_timeout_atomic(sgx_rd, st, (st & mask) == mask, 1, SGX544_TA_WAIT_US, false,
				 sdev, reg);
	sgx_wr(sdev, clr, st & mask);
	return st;
}

/*
 * One register of the TA's pass, logged as it is written: the next run's log
 * can be diffed against the list the TA was found to work with.
 */
static void ta_wr(struct pvrsgx_device *sdev, u32 reg, u32 val)
{
	drm_dbg(&sdev->base, "ta: 0x%04x = 0x%08x\n", reg, val);
	sgx_wr(sdev, reg, val);
}

/*
 * Wait for @mask in @reg through pvrsgx_ta_wait(). -ETIMEDOUT when the event
 * never arrives, logged once with the wait's name and the status that was read.
 */
static int ta_wait(struct pvrsgx_device *sdev, u32 reg, u32 mask, const char *what)
{
	u32 st = pvrsgx_ta_wait(sdev, reg, mask);

	drm_dbg(&sdev->base, "ta: %s 0x%08x\n", what, st);
	if ((st & mask) == mask)
		return 0;
	drm_err(&sdev->base, "ta: %s timed out (0x%04x & 0x%08x, read 0x%08x)\n", what, reg, mask, st);
	return SGX544_TA_ERR_TIMEOUT;
}

void pvrsgx_ta_handover(struct pvrsgx_device *sdev, u32 base)
{
	u32 head = sgx_rd(sdev, SGX544_TA_DPM_HEAD), prev = sgx_rd(sdev, SGX544_TA_DPM_PREV);
	u32 taken = sgx_rd(sdev, SGX544_TA_DPM_TAKEN), taken2 = sgx_rd(sdev, SGX544_TA_DPM_TAKEN2);

	if (!base)
		base = sgx_rd(sdev, SGX544_TA_DPM_FREE_LIST);
	ta_wr(sdev, SGX544_TA_3D_FREE_LIST, base);
	ta_wr(sdev, SGX544_TA_3D_FREE_HEAD, head);
	ta_wr(sdev, SGX544_TA_3D_FREE_PREV, prev << SGX544_TA_PAGE_SHIFT);
	ta_wr(sdev, SGX544_TA_3D_FREE_START,
	      taken >> SGX544_TA_PAGE_SHIFT | (taken2 >> SGX544_TA_PAGE_SHIFT) << SGX544_TA_PAGE_SHIFT);
	ta_wr(sdev, SGX544_TA_3D_FREE_CTL, SGX544_TA_3D_FREE_CTL_3D);
	ta_wr(sdev, SGX544_TA_3D_FREE_ON, SGX544_TA_3D_FREE_ON_RUN);
}

/*
 * The TA's registers, in the order the tablet ran them (sgx544-a31.md, "A TA
 * pass"): the DPM's free-list load, the state page and the clear, the tiling set
 * at the kernel's addresses, the kick, then the hand-over to the 3D. The 3D's
 * own registers come after, from pvrsgx_transfer_sgx544_setup().
 *
 * What each register does beyond its name is not known; the values are the
 * working render's, carried over as they were.
 *
 * A wait that never arrives ends the pass here: the hand-over would give the 3D
 * the TA's half-made counters, and the 3D writing through that free list hangs
 * the SoC. The caller fails the job and resets the core.
 */
int pvrsgx_ta_setup(struct pvrsgx_job *job)
{
	struct pvrsgx_device *sdev = job->ctx->sdev;
	struct pvrsgx_ta_ctx *ta = job->transfer.ta;
	const struct drm_powervr_sgx_ext_sgx544_ta *e = &job->transfer.xfer.sgx544_ta;
	u32 err;

	if (!ta)
		return 0;
	ta->sent = true;

	/* The DPM's free list, as new: the PB's own range and thresholds. */
	ta_wr(sdev, SGX544_TA_DPM_FREE_LIST, kobj_va(ta->pb->freelist));
	ta_wr(sdev, SGX544_TA_DPM_FREE_RANGE, ta->last << SGX544_TA_PAGE_SHIFT | ta->first);
	ta_wr(sdev, SGX544_TA_DPM_FREE_TAIL, (ta->last - 1) << SGX544_TA_PAGE_SHIFT);
	ta_wr(sdev, SGX544_TA_DPM_FREE_NEXT, SGX544_TA_DPM_FREE_NEXT_NONE);
	ta_wr(sdev, SGX544_TA_DPM_TA_THRESH, ta->pb->ta_pages);
	ta_wr(sdev, SGX544_TA_DPM_ZLS_THRESH, ta->pb->zls_pages);
	ta_wr(sdev, SGX544_TA_DPM_PDS_THRESH, ta->pb->zls_pages | SGX544_TA_DPM_THRESH_HIGH);
	ta_wr(sdev, SGX544_TA_DPM_CTL, SGX544_TA_DPM_CTL_LOAD);
	ta_wr(sdev, SGX544_TA_DPM_STATE_CTL, SGX544_TA_DPM_STATE_LOAD);
	ta_wr(sdev, SGX544_TA_DPM_FREE_CTL, SGX544_TA_DPM_FREE_LOAD);
	err = ta_wait(sdev, SGX_CR_EVENT_STATUS2, SGX544_TA_EVT_FREE_LOADED,
		      SGX544_TA_WAIT_FREE_LIST);
	if (err)
		return err;

	/* The state table's slot and the state page. */
	ta_wr(sdev, SGX544_TA_DPM_SLOT, SGX544_TA_DPM_SLOT_RENDER);
	ta_wr(sdev, SGX544_TA_DPM_STATE_PAGE, kobj_va(ta->state));

	/* The state and control clear. */
	ta_wr(sdev, SGX544_TA_DPM_CLEAR_A, SGX544_TA_DPM_CLEAR_RUN);
	ta_wr(sdev, SGX544_TA_DPM_CLEAR_B, SGX544_TA_DPM_CLEAR_RUN);
	err = ta_wait(sdev, SGX_CR_EVENT_STATUS, SGX544_TA_EVT_CLEARED, SGX544_TA_WAIT_CLEARED);
	if (err)
		return err;

	/* The TA's request base and the tiling set, at the kernel's addresses. */
	ta_wr(sdev, SGX_CR_BIF_TA_REQ_BASE, ta->pb->base);
	ta_wr(sdev, SGX544_TA_TILE_X, SGX544_TA_TILE_NONE);
	ta_wr(sdev, SGX544_TA_TILE_Y, SGX544_TA_TILE_XY_RENDER);
	ta_wr(sdev, SGX544_TA_TILE_Z, SGX544_TA_TILE_XY_RENDER);
	ta_wr(sdev, SGX544_TA_TILE_WH, SGX544_TA_TILE_WH_RENDER);
	ta_wr(sdev, SGX544_TA_TILE_FLAGS, SGX544_TA_TILE_FLAGS_RENDER);
	ta_wr(sdev, SGX544_TA_TILE_TA_FLAGS, SGX544_TA_TILE_TA_FLAGS_RENDER);
	/*
	 * The region array: the TA marks it and the 3D walks it, so both take the
	 * one address the client gave (sgx544-a31.md, step 4b's design).
	 */
	ta_wr(sdev, SGX544_TA_TILE_RGN, (u32)job->transfer.xfer.sgx544_transfer_regions
								.region_headers_addr);
	ta_wr(sdev, SGX544_TA_TILE_TAIL, kobj_va(ta->tail));
	ta_wr(sdev, SGX544_TA_TILE_VDM, (u32)e->vdm_addr);
	ta_wr(sdev, SGX544_TA_TILE_MISC, SGX544_TA_TILE_MISC_RENDER);
	ta_wr(sdev, SGX544_TA_TILE_COLOR, SGX544_TA_TILE_COLOR_CLEAR);
	ta_wr(sdev, SGX544_TA_TILE_COLOR2, SGX544_TA_TILE_COLOR_CLEAR);
	ta_wr(sdev, SGX544_TA_TILE_SCREEN, SGX544_TA_TILE_SCREEN_WORKING);
	ta_wr(sdev, SGX544_TA_TILE_SAMPLES, SGX544_TA_TILE_SAMPLES_1);
	ta_wr(sdev, SGX544_TA_TILE_SAMPLE_POS, SGX544_TA_TILE_SAMPLE_POS_CENTER);
	ta_wr(sdev, SGX544_TA_TILE_SAMPLE_CTL, SGX544_TA_TILE_SAMPLE_CTL_RENDER);
	ta_wr(sdev, SGX544_TA_TILE_EVENT, SGX544_TA_TILE_EVENT_RENDER);
	ta_wr(sdev, SGX544_TA_TILE_TAIL_CTL, SGX544_TA_TILE_TAIL_CTL_ON);

	/* The kick, and the wait for the TA to finish. */
	ta_wr(sdev, SGX544_TA_KICK, SGX544_TA_KICK_RUN);
	err = ta_wait(sdev, SGX_CR_EVENT_STATUS, SGX544_TA_EVT_TA_FINISHED,
		      SGX544_TA_WAIT_FINISHED);
	if (err)
		return err;

	/* The 3D's free list from the TA's live counters. */
	pvrsgx_ta_handover(sdev, 0);
	return ta_wait(sdev, SGX_CR_EVENT_STATUS2, SGX544_TA_EVT_HANDOVER_DONE,
		      SGX544_TA_WAIT_HANDOVER);
}