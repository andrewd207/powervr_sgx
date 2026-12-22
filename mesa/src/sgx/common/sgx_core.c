/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>

#include "sgx_core.h"

static const struct sgx_core sgx_cores[] = {
   {
      /* Intel CE5300 (revision 1.0.14) and Cedarview (1.0.13) */
      .name = "SGX545",
      .id = 0x0115,
      .rev_min = 0x0001000d,
      .rev_max = 0x0001000e,
      .usse = SGX_USSE1,
      .verified_on = "Intel CE5300, Intel Cedarview (N2600)",

      .max_texture_size = 2048,
      .max_cube_levels = 12,
      /* fragment units: each sample brings its own state words, so the
       * count is the SA left for them (ISA.md "Texture units"); 16 as
       * Direct3D 9, whose ports bind them without asking */
      .samplers = 16,
      .vs_inputs = 16,
      .vs_outputs = 11,
      .fs_inputs = 10,
      .gl_max_temps = 64,
      .temps = 124,
      .pa_regs = 128,
      .sa_regs = 128,
      .coord_sets = 10,
      .max_iters = 16,
      .max_samples = 16,
      .fragcoord_iter = 14,
      .rt_max_width = 2048,
      .rt_max_height = 2048,
      .rt_max_samples = 1,
      /* ISPB b8-15 is width * 16 truncated at 0xff (docs/STATE.md, "Lines and
       * points"), so 15.9375 is the largest width the field takes and a
       * 15.9375-wide line rasterizes 15 pixels across (mesa/tests/
       * sgx_linewidth: width 16 -> 15 columns, 15 -> 15): the range stops at
       * the widest one that comes out as it says */
      .line_width_max = 15,
      .point_size_max = 511,

      .vertex_task_dwords = 128,
      .vertex_task_max = 16,
      .dma_chunk_dwords = 16,

      .f16 = true,
      .c10 = true,
      .efo_coissue = true,
      .idx_regs = true,
      .ld_const_mem = true,
      .pds_samples = true,
      .f16_sample_return = true,

      .sample_texture_heap_only = true,
      .npot_mip_hangs = true,
   },
   {
      /* SGX530 revision 1.2.5. Only what host-tiled frames use is known
       * (docs/porting/cores/sgx530.md); the rest is the SGX545's or less,
       * and every feature the core isn't known to have is off. */
      .name = "SGX530",
      .id = 0x0112,
      .rev_min = 0x00010205,
      .rev_max = 0x00010205,
      .usse = SGX_USSE1,
      .verified_on = NULL,

      .max_texture_size = 2048,
      .max_cube_levels = 12,
      .samplers = 8,
      .vs_inputs = 16,
      .vs_outputs = 8,
      .fs_inputs = 8,
      .gl_max_temps = 64,
      .temps = 64,
      .pa_regs = 128,
      .sa_regs = 128,
      .coord_sets = 8,
      .max_iters = 8,
      .max_samples = 8,
      .fragcoord_iter = 14,
      .rt_max_width = 2048,
      .rt_max_height = 2048,
      .rt_max_samples = 1,
      .line_width_max = 16,
      .point_size_max = 511,

      .vertex_task_dwords = 128,
      .vertex_task_max = 16,
      .dma_chunk_dwords = 16,

      .pds_samples = true,
      .host_tiled = true,
      .sample_texture_heap_only = true,
   },
   {
      /* Allwinner A31's SGX544MP2, revision 1.1.5 (the kernel reads CORE_ID
       * 0x01191201). The target is the full hardware path: the TA running
       * vertex programs on the GPU, then the 3D (sgx_frame544.c). The TA
       * pass is being brought up; until it draws, the winsys refuses to
       * record frames on this core (sgx544_frame_supported()). Limits are
       * what has run, not what the core has
       * (docs/porting/cores/sgx544-mesa-plan.md). */
      .name = "SGX544",
      .id = 0x0119,                /* [HW] */
      .rev_min = 0x00010105,       /* [HW] */
      .rev_max = 0x00010105,
      .usse = SGX_USSE2,           /* [HW] */
      .verified_on = NULL,         /* nothing GL has run yet */

      .max_texture_size = 4096,    /* [G] T1 holds each side less one in 12 bits
                                    * (sgx544-a31.md round 45); sampled only: a
                                    * render target stops at rt_max_width */
      .max_cube_levels = 12,       /* [HW] 32 x 32 cubes ran (round 47); the PDS samples the vec3 */
      .samplers = 16,              /* the PDS samples one, further units are dependent reads (smp) */
      .vs_inputs = 16,             /* [G] */
      .vs_outputs = 10,            /* position, eight sets and the point size */
      .fs_inputs = 8,              /* [HW] the sets a pixel task iterates (SGXWS_544_ITERS_MAX) */
      .gl_max_temps = 64,          /* the compiler allocates and spills its own */
      .temps = 14,                 /* [HW] */
      .pa_regs = 16,               /* [HW] the window, 4 units of 4 */
      .sa_regs = 0,                /* [HW] no secondary load known */
      .coord_sets = 1,             /* [HW] */
      .max_iters = 1,              /* [HW] */
      .max_samples = 1,            /* [HW] */
      .fragcoord_iter = 14,        /* [D] */
      .rt_max_width = 2048,        /* [HW] the 2048x2048 and 2048x1536 target
                                    * runs, two cores, the 4 x 4 macrotile
                                    * grid (sgx544-a31.md round 32) */
      .rt_max_height = 2048,
      .rt_max_samples = 1,
      /* no line width field is known on the SGX544: every line is one pixel wide
       * (sgx544-a31.md "Points and lines") */
      .line_width_max = 1,         /* [HW] */
      .point_size_max = 511,       /* [HW] the vertex program clamps the size to 511 */

      .vertex_task_dwords = 128,   /* [G] the SGX545's */
      .vertex_task_max = 16,       /* [G] */
      .dma_chunk_dwords = 16,      /* [G] */

      .pds_samples = true,         /* [HW] DOUTI + DOUTT put the texel in pa */
      .host_tiled = false,         /* the TA path is the target */
   },
};

const struct sgx_core *
sgx_core_lookup(uint32_t core_id, uint32_t core_revision)
{
   for (size_t i = 0; i < sizeof(sgx_cores) / sizeof(sgx_cores[0]); i++) {
      const struct sgx_core *c = &sgx_cores[i];

      if (c->id == core_id >> 16 && core_revision >= c->rev_min &&
          core_revision <= c->rev_max)
         return c;
   }
   return NULL;
}
