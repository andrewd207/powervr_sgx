/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright © 2026 Joseph Telaak */

#ifndef PVRSGX_TRANSFER_H
#define PVRSGX_TRANSFER_H

#include <linux/types.h>

#include "pvrsgx_cmd_defs.h"

struct drm_file;
struct drm_powervr_sgx_cmd_ta_kick;
struct drm_powervr_sgx_job;
struct pvrsgx_context;
struct pvrsgx_device;
struct pvrsgx_job;
struct pvrsgx_kobj;
struct pvrsgx_ta_ctx;
struct seq_buf;

/* A transfer context's firmware half: HW transfer context, command ring, completion sync. */
struct pvrsgx_transfer_ctx {
	struct pvrsgx_kobj *hwctx, *ccb, *ccbctl, *done;
	u32 ccb_woff;
	/* A command for it was built: its objects may be the GPU's. */
	bool sent;
};

struct pvrsgx_transfer_job {
	struct pvrsgx_cmd_transfer_all xfer;
	bool dst_twiddled;
	u32 cmd_off;
	/* The job's TA pass, or NULL when it named no TA extension (pvrsgx_ta.c). */
	struct pvrsgx_ta_ctx *ta;
};

int pvrsgx_transfer_ctx_init(struct pvrsgx_device *sdev, struct pvrsgx_context *ctx);
void pvrsgx_transfer_ctx_fini(struct pvrsgx_device *sdev, struct pvrsgx_context *ctx);
int pvrsgx_transfer_job_init(struct drm_file *file, struct pvrsgx_job *job,
			     const struct drm_powervr_sgx_job *in);
/*
 * An SGX544 render job, checked and turned into the transfer that runs it
 * (DRM_POWERVR_SGX_EXT_SGX544_TRANSFER_REGIONS, and SGX544_TA for a TA kick):
 * the job is a transfer job from then on.
 */
int pvrsgx_transfer_sgx544_render_init(struct drm_file *file, struct pvrsgx_job *job,
				       const struct drm_powervr_sgx_job *in);
/*
 * That transfer from the render command (@r_present its extensions), its TA
 * kick or NULL, and the RT dataset's size. -EINVAL without the SGX544 render
 * extension, -EOPNOTSUPP for depth, stencil or a depth bias.
 */
int pvrsgx_transfer_sgx544_from_render(const struct pvrsgx_cmd_render_all *r, u64 r_present,
				       const struct drm_powervr_sgx_cmd_ta_kick *kick,
				       u32 width, u32 height,
				       struct pvrsgx_cmd_transfer_all *x, u64 *x_present);
/* The SGX544's own 3D registers, before a 3D-only render on that core. */
void pvrsgx_transfer_sgx544_setup(struct pvrsgx_job *job);
void pvrsgx_transfer_job_build(struct pvrsgx_job *job, u32 data[6]);
void pvrsgx_transfer_dump(struct seq_buf *sb, struct pvrsgx_job *job);

#endif /* PVRSGX_TRANSFER_H */
