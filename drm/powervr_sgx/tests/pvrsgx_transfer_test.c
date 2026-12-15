// SPDX-License-Identifier: GPL-2.0-only
/* Copyright © 2026 Joseph Telaak */

/*
 * KUnit tests of the SGX544 render job's translation, included from
 * pvrsgx_transfer.c: the transfer with the region and TA extensions that the
 * render command, its kick and the RT dataset's size become.
 */

#include <kunit/test.h>

#define T_BG_BLOCK		0x3e000200ULL
#define T_REGIONS		0x3e001000ULL
#define T_VDM			0x3e002000ULL
#define T_PIXEL_EVENT		0x2e000100ULL
#define T_PIXEL_EVENT_ROWS	4
#define T_BG_DEPTH_F32		0x3f800000	/* 1.0 */
#define T_WIDTH_PX		100	/* 4 tiles of 32, the last partly covered */
#define T_HEIGHT_PX		64	/* 2 tiles of 32 */
#define T_LAST_TILE_X		3
#define T_LAST_TILE_Y		1

static void good_render(struct pvrsgx_cmd_render_all *r, u64 *present)
{
	memset(r, 0, sizeof(*r));
	r->base.pixel_event_pds_addr = T_PIXEL_EVENT;
	r->base.pixel_event_pds_rows = T_PIXEL_EVENT_ROWS;
	r->base.bg_depth_f32 = T_BG_DEPTH_F32;
	r->sgx544_render.bg_block_addr = T_BG_BLOCK;
	r->sgx544_render.region_headers_addr = T_REGIONS;
	*present = BIT_ULL(DRM_POWERVR_SGX_EXT_SGX544_RENDER);
}

/* With a TA kick: the transfer with both extensions, over the whole target. */
static void transfer_test_render_ta(struct kunit *test)
{
	struct drm_powervr_sgx_cmd_ta_kick kick = { .vdm_base = T_VDM };
	struct pvrsgx_cmd_transfer_all *x = kunit_kzalloc(test, sizeof(*x), GFP_KERNEL);
	struct pvrsgx_cmd_render_all *r = kunit_kzalloc(test, sizeof(*r), GFP_KERNEL);
	u64 rp, xp;

	KUNIT_ASSERT_NOT_NULL(test, x);
	KUNIT_ASSERT_NOT_NULL(test, r);
	good_render(r, &rp);
	KUNIT_ASSERT_EQ(test, pvrsgx_transfer_sgx544_from_render(r, rp, &kick, T_WIDTH_PX,
								 T_HEIGHT_PX, x, &xp), 0);
	KUNIT_EXPECT_EQ(test, xp, BIT_ULL(DRM_POWERVR_SGX_EXT_SGX544_TRANSFER_REGIONS) |
				  BIT_ULL(DRM_POWERVR_SGX_EXT_SGX544_TA));
	KUNIT_EXPECT_EQ(test, x->base.bg_block_addr, T_BG_BLOCK);
	KUNIT_EXPECT_EQ(test, x->base.pixel_event_pds_addr, T_PIXEL_EVENT);
	KUNIT_EXPECT_EQ(test, x->base.pixel_event_pds_rows, T_PIXEL_EVENT_ROWS);
	KUNIT_EXPECT_EQ(test, x->base.bg_depth_f32, T_BG_DEPTH_F32);
	KUNIT_EXPECT_EQ(test, x->base.first_tile_x, 0);
	KUNIT_EXPECT_EQ(test, x->base.first_tile_y, 0);
	KUNIT_EXPECT_EQ(test, x->base.last_tile_x, T_LAST_TILE_X);
	KUNIT_EXPECT_EQ(test, x->base.last_tile_y, T_LAST_TILE_Y);
	KUNIT_EXPECT_EQ(test, x->sgx544_transfer_regions.region_headers_addr, T_REGIONS);
	KUNIT_EXPECT_EQ(test, x->sgx544_ta.vdm_addr, T_VDM);
	KUNIT_EXPECT_EQ(test, x->sgx544_ta.width, T_WIDTH_PX);
	KUNIT_EXPECT_EQ(test, x->sgx544_ta.height, T_HEIGHT_PX);
	/* What the transfer's own cross-field checks say of it. */
	KUNIT_EXPECT_EQ(test, pvrsgx_check_transfer(x), 0);
}

/* No TA kick: a 3D-only render, the region extension alone. */
static void transfer_test_render_3d_only(struct kunit *test)
{
	struct pvrsgx_cmd_transfer_all *x = kunit_kzalloc(test, sizeof(*x), GFP_KERNEL);
	struct pvrsgx_cmd_render_all *r = kunit_kzalloc(test, sizeof(*r), GFP_KERNEL);
	u64 rp, xp;

	KUNIT_ASSERT_NOT_NULL(test, x);
	KUNIT_ASSERT_NOT_NULL(test, r);
	good_render(r, &rp);
	KUNIT_ASSERT_EQ(test, pvrsgx_transfer_sgx544_from_render(r, rp, NULL, T_WIDTH_PX,
								 T_HEIGHT_PX, x, &xp), 0);
	KUNIT_EXPECT_EQ(test, xp, BIT_ULL(DRM_POWERVR_SGX_EXT_SGX544_TRANSFER_REGIONS));
	KUNIT_EXPECT_EQ(test, x->sgx544_ta.vdm_addr, 0);
	KUNIT_EXPECT_EQ(test, x->sgx544_transfer_regions.region_headers_addr, T_REGIONS);
	KUNIT_EXPECT_EQ(test, pvrsgx_check_transfer(x), 0);
}

/* What the core cannot run yet, and a render without its extension. */
static void transfer_test_render_refused(struct kunit *test)
{
	struct pvrsgx_cmd_transfer_all *x = kunit_kzalloc(test, sizeof(*x), GFP_KERNEL);
	struct pvrsgx_cmd_render_all *r = kunit_kzalloc(test, sizeof(*r), GFP_KERNEL);
	u64 rp, xp;

	KUNIT_ASSERT_NOT_NULL(test, x);
	KUNIT_ASSERT_NOT_NULL(test, r);
	good_render(r, &rp);
	KUNIT_EXPECT_EQ(test, pvrsgx_transfer_sgx544_from_render(r, 0, NULL, T_WIDTH_PX,
								 T_HEIGHT_PX, x, &xp), -EINVAL);
	KUNIT_EXPECT_EQ(test, pvrsgx_transfer_sgx544_from_render(r, rp, NULL, 0, T_HEIGHT_PX,
								 x, &xp), -EINVAL);
	r->base.depth_addr = T_BG_BLOCK;
	KUNIT_EXPECT_EQ(test, pvrsgx_transfer_sgx544_from_render(r, rp, NULL, T_WIDTH_PX,
								 T_HEIGHT_PX, x, &xp), -EOPNOTSUPP);
	r->base.depth_addr = 0;
	r->base.stencil_addr = T_BG_BLOCK;
	KUNIT_EXPECT_EQ(test, pvrsgx_transfer_sgx544_from_render(r, rp, NULL, T_WIDTH_PX,
								 T_HEIGHT_PX, x, &xp), -EOPNOTSUPP);
	r->base.stencil_addr = 0;
	r->base.depth_bias_units = 1;
	KUNIT_EXPECT_EQ(test, pvrsgx_transfer_sgx544_from_render(r, rp, NULL, T_WIDTH_PX,
								 T_HEIGHT_PX, x, &xp), -EOPNOTSUPP);
}

static struct kunit_case pvrsgx_transfer_test_cases[] = {
	KUNIT_CASE(transfer_test_render_ta),
	KUNIT_CASE(transfer_test_render_3d_only),
	KUNIT_CASE(transfer_test_render_refused),
	{}
};

static struct kunit_suite pvrsgx_transfer_test_suite = {
	.name = "powervr_sgx_transfer",
	.test_cases = pvrsgx_transfer_test_cases,
};

kunit_test_suite(pvrsgx_transfer_test_suite);
