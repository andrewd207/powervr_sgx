/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * SGX544 frames (sgx_frame544.c). A frame is two stages, as the SGX545's
 * render is (sgx_frame.c):
 *
 *  - the TA stage: the draws' VDM stream, run by the kernel's TA pass
 *    (DRM_POWERVR_SGX_EXT_SGX544_TA: the stream's address, the target's
 *    width and height), which writes the parameter buffer and marks the
 *    region array. Not brought up yet: sgx544_frame_ta() refuses.
 *  - the 3D stage: the background block, the region array, the pixel
 *    event and its end-of-tile and end-of-render tasks, run as a transfer
 *    job with DRM_POWERVR_SGX_EXT_SGX544_TRANSFER_REGIONS.
 *
 * The builders are pure: each writes words into a caller's buffer, so
 * sgx_frame544_test.c checks them word for word.
 */
#ifndef SGX_FRAME544_H
#define SGX_FRAME544_H

#include <stdbool.h>
#include <stdint.h>

#include "sgx544_words.h"

struct sgx_core;

/* What the kick sends: one transfer job (sgx_powervr_sgx.c). */
struct sgxws_sgx544_job {
   uint32_t bg_block;
   uint32_t pixel_event, pixel_event_rows;
   uint32_t region_headers;        /* the extension's region array */
   uint32_t last_tile_x, last_tile_y; /* 32-pixel tiles */
   float bg_depth;
   /* the TA pass: the VDM stream's address, 0 for a 3D-only render */
   uint32_t vdm;
   uint32_t width, height;
};

/* A vertex of a host-written object, in pixels. */
struct sgx544_vertex {
   float x, y, z;
};

/* Where the USSE pixel code heap is, for DOUTU words. */
struct sgx544_code_heap {
   uint32_t base;          /* the heap's device address */
   unsigned window_log2;   /* each code base's window */
   unsigned base_index;    /* the heap's first code base */
};

#define SGX544_CLEAR_PROGRAM_TAIL_NOPS 16u /* nops after the end, as the blit's */
#define SGX544_CLEAR_PROGRAM_WORDS  (2u * (4u + SGX544_CLEAR_PROGRAM_TAIL_NOPS))
#define SGX544_NOP_TASK_WORDS       4u
#define SGX544_EOT_TASK_WORDS       (2u * (1u + SGX544_EOT_REGS + 1u))
#define SGX544_EOR_TASK_WORDS       (2u * (1u + SGX544_EOR_REGS + 1u))
#define SGX544_SECONDARY_DATA_ROWS  1u
#define SGX544_SECONDARY_WORDS      (SGX544_PDS_ROW_WORDS * SGX544_SECONDARY_DATA_ROWS + 2u)
#define SGX544_PRIMARY_DATA_ROWS    3u
#define SGX544_PRIMARY_CODE_WORDS   4u
#define SGX544_PRIMARY_WORDS        (SGX544_PDS_ROW_WORDS * SGX544_PRIMARY_DATA_ROWS + \
                                     SGX544_PRIMARY_CODE_WORDS)
#define SGX544_RGN_WORDS            (SGX544_RGN_ENTRIES * SGX544_RGN_ENTRY_WORDS)

/* ---- the builders ---- */

uint32_t sgx544_req_base(uint32_t bg_block_va);
uint32_t sgx544_pds_state_word(uint32_t pds_va);
/* word 1 with its window sized for temps temporaries and pa0-pa1; false if
 * they need more than the 16 registers run so far */
bool sgx544_pctl_window(uint32_t word1, unsigned temps, uint32_t *out);
/* the pixel control word of a task with temps temporaries */
bool sgx544_pctl(unsigned temps, uint32_t *out);
uint32_t sgx544_doutu_w0(const struct sgx544_code_heap *h, uint32_t use_va, unsigned temps);
/* DOUTU src1 row r, the selects of a secondary or primary */
uint32_t sgx544_pds_doutu(unsigned row);

void sgx544_bg_block(uint32_t secondary_va, uint32_t pctl, uint32_t primary_va,
                     unsigned w, unsigned h, uint32_t out[SGX544_BG_WORDS]);
/* the region array for tiles_x x tiles_y 32-pixel tiles, each tile's
 * stream at stream_base + k * 64 in entry order; false if out of range */
bool sgx544_region_array(unsigned tiles_x, unsigned tiles_y, uint32_t stream_base,
                         uint32_t request_base, uint32_t out[SGX544_RGN_WORDS]);
/* a tile's stream naming one object whose ISP words are at isp_va */
void sgx544_stream(uint32_t isp_va, uint32_t request_base,
                   uint32_t out[SGX544_STREAM_WORDS]);
/* one triangle, its window sized for temps; false if too many */
bool sgx544_object(const uint32_t pds_words[SGX544_OBJ_PDS_WORDS], unsigned temps,
                   uint32_t colour, const struct sgx544_vertex v[SGX544_OBJ_VERTICES],
                   uint32_t out[SGX544_OBJ_WORDS]);
/* the end-of-tile task (render form) writing a w x h target at dst_va */
unsigned sgx544_eot_task(uint32_t dst_va, unsigned w, unsigned h,
                         uint32_t out[SGX544_EOT_TASK_WORDS]);
/* the end-of-render task */
unsigned sgx544_eor_task(uint32_t out[SGX544_EOR_TASK_WORDS]);
/* the pixel-event program: the two tasks' DOUTU words 0 */
unsigned sgx544_pixel_event(uint32_t eot_w0, uint32_t eor_w0, uint32_t out[SGX544_PE_WORDS]);
/* fa440700; nop [end] */
unsigned sgx544_nop_task(uint32_t out[SGX544_NOP_TASK_WORDS]);
/* the clear's pixel task: fa440700; limm o0, #argb; fa440700; nop [end]; nops */
unsigned sgx544_clear_program(uint32_t argb, uint32_t out[SGX544_CLEAR_PROGRAM_WORDS]);
/* the background's secondary program: DOUTU of the task at nop_w0, HALT */
unsigned sgx544_secondary(uint32_t nop_w0, uint32_t out[SGX544_SECONDARY_WORDS]);
/* an untextured primary program: DOUTU of the task at task_w0, HALT */
unsigned sgx544_primary_untextured(uint32_t task_w0, uint32_t out[SGX544_PRIMARY_WORDS]);

/* ---- a frame ---- */

/* Where each of the frame's buffers sits (device addresses). */
struct sgx544_frame_layout {
   uint32_t bg_block, region_headers, streams, object;
   uint32_t pds_secondary, pds_primary, pds_event;
   uint32_t use_nop, use_pixel, use_eot, use_eor;
   uint32_t target;
};

struct sgx544_frame {
   /* the caller's */
   unsigned width, height;
   uint32_t clear_argb;
   struct sgx544_code_heap code;
   struct sgx544_frame_layout va;
   uint32_t vdm; /* the TA stage's stream, 0 for none */

   /* what the stages write, for the caller to put at va */
   uint32_t bg[SGX544_BG_WORDS];
   uint32_t rgn[SGX544_RGN_WORDS];
   uint32_t streams[SGX544_RGN_ENTRIES * SGX544_STREAM_STRIDE_WORDS];
   unsigned n_streams;
   uint32_t object[SGX544_OBJ_WORDS];
   uint32_t secondary[SGX544_SECONDARY_WORDS];
   uint32_t primary[SGX544_PRIMARY_WORDS];
   uint32_t pixel_event[SGX544_PE_WORDS];
   uint32_t nop[SGX544_NOP_TASK_WORDS];
   uint32_t pixel[SGX544_CLEAR_PROGRAM_WORDS];
   uint32_t eot[SGX544_EOT_TASK_WORDS];
   uint32_t eor[SGX544_EOR_TASK_WORDS];
   struct sgxws_sgx544_job job;
};

/* Whether the winsys can record frames on this core. The SGX544's need the
 * TA stage, which is not brought up: false, with the reason logged. */
bool sgx544_frame_supported(const struct sgx_core *core);

/* The TA stage: the draws' VDM stream. Not brought up: -ENOTSUP. */
int sgx544_frame_ta(struct sgx544_frame *f);

/* The 3D stage: the background, the region array, the pixel event and the
 * end-of-tile and end-of-render tasks, and the job. 0 or -errno. */
int sgx544_frame_3d(struct sgx544_frame *f);

/* The clear's objects for a 3D-only render (no TA pass): one triangle over
 * the target and a stream per tile naming it, as the tablet's 3D-only
 * render runs them. With a TA pass the TA writes these. 0 or -errno. */
int sgx544_frame_clear_objects(struct sgx544_frame *f);

#endif
