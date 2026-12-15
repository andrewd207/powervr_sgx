/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * SGX544 frames: the TA stage and the 3D stage (sgx_frame544.h), and the
 * pure builders of every word the 3D stage writes. Each builder makes the
 * words the reference client (drm/tests/powervr_sgx_blit.c) makes for the
 * 3D-only render that writes a 64x64 target on the tablet
 * (docs/porting/cores/sgx544-a31.md, docs/porting/cores/sgx544-mesa-plan.md);
 * sgx_frame544_test.c holds them to it word for word.
 */
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "util/log.h"

#include "sgx_core.h"
#include "sgx_frame544.h"

/* ------------------------------------------------------------ addresses */

uint32_t
sgx544_req_base(uint32_t bg_block_va)
{
   return bg_block_va - bg_block_va % SGX544_REQ_BASE_ALIGN_BYTES;
}

uint32_t
sgx544_pds_state_word(uint32_t pds_va)
{
   return FIELD_PREP(SGX544_PDS_STATE_ADDR_MASK, pds_va / SGX544_PDS_STATE_ADDR_UNIT_BYTES);
}

static uint32_t
f32_bits(float f)
{
   uint32_t u;

   memcpy(&u, &f, sizeof(u));
   return u;
}

/* -------------------------------------------------------- pixel control */

bool
sgx544_pctl_window(uint32_t word1, unsigned temps, uint32_t *out)
{
   unsigned units = (temps + SGX544_PIXEL_TASK_PA_REGS + SGX544_PCTL_WINDOW_REGS_PER_UNIT - 1) /
                    SGX544_PCTL_WINDOW_REGS_PER_UNIT;

   if (units > SGX544_PCTL_WINDOW_UNITS_MAX)
      return false;
   *out = (word1 & ~SGX544_PCTL_WINDOW_MASK) | FIELD_PREP(SGX544_PCTL_WINDOW_MASK, units);
   return true;
}

bool
sgx544_pctl(unsigned temps, uint32_t *out)
{
   return sgx544_pctl_window(SGX544_PCTL_RAW_OTHER, temps, out);
}

/* ------------------------------------------------------------------ PDS */

static uint32_t
pds_movs(unsigned src1_row, unsigned src2_row, bool sel0, unsigned sel1, unsigned sel2,
         unsigned sel3, unsigned dest)
{
   return FIELD_PREP(SGX544_PDS_OP_MASK, SGX544_PDS_OP_VAL_MOVS) |
          FIELD_PREP(SGX544_PDS_CC_MASK, SGX544_PDS_CC_VAL_ALWAYS) |
          FIELD_PREP(SGX544_PDS_MOVS_SRC1_MASK, src1_row) |
          FIELD_PREP(SGX544_PDS_MOVS_SRC2_MASK, src2_row) |
          (sel0 ? SGX544_PDS_MOVS_SEL0_FLAG : 0) |
          FIELD_PREP(SGX544_PDS_MOVS_SEL1_MASK, sel1) |
          FIELD_PREP(SGX544_PDS_MOVS_SEL2_MASK, sel2) |
          FIELD_PREP(SGX544_PDS_MOVS_SEL3_MASK, sel3) |
          FIELD_PREP(SGX544_PDS_MOVS_DEST_MASK, dest);
}

static uint32_t
pds_alu(unsigned op, bool and_, unsigned src1, unsigned src2, unsigned dst)
{
   return FIELD_PREP(SGX544_PDS_OP_MASK, op) |
          FIELD_PREP(SGX544_PDS_CC_MASK, SGX544_PDS_CC_VAL_ALWAYS) |
          (and_ ? SGX544_PDS_LOGIC_AND_FLAG : 0) |
          FIELD_PREP(SGX544_PDS_ALU_SRC1_MASK, src1) |
          FIELD_PREP(SGX544_PDS_ALU_SRC2_MASK, src2) |
          FIELD_PREP(SGX544_PDS_ALU_DST_MASK, dst);
}

static uint32_t
pds_cmov(unsigned src1, unsigned src2, unsigned dst)
{
   return FIELD_PREP(SGX544_PDS_OP_MASK, SGX544_PDS_OP_VAL_CMOV) |
          FIELD_PREP(SGX544_PDS_ALU_SRC1_MASK, src1) |
          FIELD_PREP(SGX544_PDS_ALU_SRC2_MASK, src2) |
          FIELD_PREP(SGX544_PDS_ALU_DST_MASK, dst);
}

static uint32_t
pds_bra(unsigned cc, bool inv, unsigned target)
{
   return FIELD_PREP(SGX544_PDS_OP_MASK, SGX544_PDS_OP_VAL_BRA) |
          FIELD_PREP(SGX544_PDS_CC_MASK, cc) |
          (inv ? SGX544_PDS_BRA_INV_FLAG : 0) |
          FIELD_PREP(SGX544_PDS_BRA_TARGET_MASK, target);
}

uint32_t
sgx544_pds_doutu(unsigned row)
{
   return pds_movs(row, 0, false, 0, SGX544_PDS_DOUTU_SEL2_VAL,
                   SGX544_PDS_DOUTU_SEL3_VAL_PRIMARY, SGX544_PDS_MOVS_DEST_VAL_DOUTU);
}

uint32_t
sgx544_doutu_w0(const struct sgx544_code_heap *h, uint32_t use_va, unsigned temps)
{
   uint32_t off = use_va - h->base, window = 1u << h->window_log2;
   uint32_t in = off % window;

   return FIELD_PREP(SGX544_DOUTU_W0_TEMPS_MASK,
                     (temps + SGX544_DOUTU_TEMPS_PER_UNIT - 1) / SGX544_DOUTU_TEMPS_PER_UNIT) |
          FIELD_PREP(SGX544_DOUTU_W0_OFFSET_MASK, in - in % SGX544_DOUTU_OFFSET_ALIGN_BYTES) |
          FIELD_PREP(SGX544_DOUTU_W0_BASE_MASK, off / window + h->base_index);
}

/* A DOUTU, then HALT, after rows data rows: words 0 and 1 the task. */
static unsigned
pds_doutu_program(uint32_t task_w0, unsigned rows, unsigned code_words, uint32_t *out)
{
   unsigned data = rows * SGX544_PDS_ROW_WORDS;

   memset(out, 0, (data + code_words) * sizeof(*out));
   out[0] = task_w0;
   out[1] = SGX544_DOUTU_W1_RAW_PIXEL;
   out[data] = sgx544_pds_doutu(0);
   out[data + 1] = SGX544_PDS_RAW_HALT;
   return data + code_words;
}

unsigned
sgx544_secondary(uint32_t nop_w0, uint32_t out[SGX544_SECONDARY_WORDS])
{
   return pds_doutu_program(nop_w0, SGX544_SECONDARY_DATA_ROWS, 2, out);
}

unsigned
sgx544_primary_untextured(uint32_t task_w0, uint32_t out[SGX544_PRIMARY_WORDS])
{
   return pds_doutu_program(task_w0, SGX544_PRIMARY_DATA_ROWS, SGX544_PRIMARY_CODE_WORDS, out);
}

/*
 * The pixel-event program's operands (docs/PDS.md; sgx544-a31.md, "Sixth
 * round"): a src1 operand counts 16-bit halves, so 2 * w is DS0 word w; a
 * src2 operand counts DS1 words; 0x30 and 0x60 are temporaries; 0x40 + n,
 * read in halves 0x80 + 2n, the input registers.
 */
#define PE_S1_IN1_TEST     0x08u /* ds0[4]: data word 8 */
#define PE_S2_IN1          0x41u /* in1 */
#define PE_TMP_A           0x30u
#define PE_TMP_P           0x60u /* the test's source and the task word's temp */
#define PE_S1_IN0          0x80u /* in0 */
#define PE_S2_IN0_MASK     3u    /* ds1[3]: data word 7 */
#define PE_S2_IN0_OR       4u    /* ds1[4]: data word 10 */
#define PE_S2_W11          5u    /* ds1[5]: data word 11 */
#define PE_S1_TASK         0u    /* ds0[0]: data word 0 */
#define PE_ROW_TMP_A       24u   /* the temporaries' row: 0x30 and 0x31 */
#define PE_EOT_ROW         0u
#define PE_EOR_ROW         1u
#define PE_SKIP_EOT        3u    /* code word: the second test */
#define PE_TO_IN0_PATH     6u    /* code word: the in0 path */
#define PE_DOUTU_SEL1_IN0  1u
#define PE_DOUTU_SEL2_IN0  2u

unsigned
sgx544_pixel_event(uint32_t eot_w0, uint32_t eor_w0, uint32_t out[SGX544_PE_WORDS])
{
   uint32_t *c = out + SGX544_PE_DATA_WORDS;
   unsigned n = 0;

   memset(out, 0, SGX544_PE_WORDS * sizeof(*out));
   out[SGX544_PE_EOT_WORD] = eot_w0;
   out[SGX544_PE_EOR_WORD] = eor_w0;
   out[SGX544_PE_EOT_AGAIN_WORD] = eot_w0;
   out[SGX544_PE_W6_WORD] = SGX544_PE_W6_RAW;
   out[SGX544_PE_IN0_MASK_WORD] = SGX544_PE_IN0_RAW_MASK;
   out[SGX544_PE_IN1_TEST_WORD] = SGX544_PE_IN1_RAW_TEST;
   out[SGX544_PE_W9_WORD] = SGX544_PE_W9_RAW;
   out[SGX544_PE_IN0_OR_WORD] = SGX544_PE_IN0_RAW_OR;

   /* not the first condition: to the second test */
   c[n++] = pds_bra(SGX544_PDS_BRA_CC_VAL_PE_A, true, PE_SKIP_EOT);
   /* the end-of-tile task, its third word from the input registers */
   c[n++] = pds_movs(PE_EOT_ROW, SGX544_PDS_MOVS_SRC2_VAL_INPUTS, false, 0,
                     SGX544_PDS_DOUTU_SEL2_VAL, 0, SGX544_PDS_MOVS_DEST_VAL_DOUTU);
   c[n++] = SGX544_PDS_RAW_HALT;
   /* the second condition: to the in0 path */
   c[n++] = pds_bra(SGX544_PDS_BRA_CC_VAL_PE_B, false, PE_TO_IN0_PATH);
   /* the end-of-render task */
   c[n++] = pds_movs(PE_EOR_ROW, 0, false, 0, SGX544_PDS_DOUTU_SEL2_VAL, 0,
                     SGX544_PDS_MOVS_DEST_VAL_DOUTU);
   c[n++] = SGX544_PDS_RAW_HALT;
   /* the in0 path: in1's b8 into p0; word 1 = (in0 & word 7) | word 10; if
    * p0 the task word to the temporaries; DOUTU from them */
   c[n++] = pds_alu(SGX544_PDS_OP_VAL_LOGIC, true, PE_S1_IN1_TEST, PE_S2_IN1, PE_TMP_A);
   c[n++] = pds_alu(SGX544_PDS_OP_VAL_TEST, false, PE_TMP_P, 0, 0);
   c[n++] = pds_alu(SGX544_PDS_OP_VAL_LOGIC, true, PE_S1_IN0, PE_S2_IN0_MASK, PE_TMP_A);
   c[n++] = pds_alu(SGX544_PDS_OP_VAL_LOGIC, false, PE_TMP_P, PE_S2_IN0_OR, PE_TMP_A);
   c[n++] = pds_cmov(PE_S1_TASK, PE_S2_W11, PE_TMP_P);
   c[n++] = pds_movs(PE_ROW_TMP_A, 0, true, PE_DOUTU_SEL1_IN0, PE_DOUTU_SEL2_IN0, 0,
                     SGX544_PDS_MOVS_DEST_VAL_DOUTU);
   c[n++] = SGX544_PDS_RAW_HALT;
   assert(n == SGX544_PE_CODE_WORDS);
   return SGX544_PE_WORDS;
}

/* ----------------------------------------------------------------- USSE2 */

/* One instruction of the text notation (sgx2.xml), its two words low
 * first; false if it doesn't assemble. */
static bool
usse2(uint32_t *w, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static bool
usse2(uint32_t *w, const char *fmt, ...)
{
   struct sgx2_isa_instr in;
   char line[96], err[128];
   va_list ap;
   uint64_t word;

   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   if (!sgx2_isa_asm_line(line, &in, err, sizeof(err))) {
      mesa_loge("sgx: SGX544 \"%s\": %s", line, err);
      return false;
   }
   word = sgx2_isa_encode(&in, SGX2_ISA_CORE_SGX544);
   w[0] = (uint32_t)word;
   w[1] = (uint32_t)(word >> 32);
   return true;
}

/* The word every SGX544 task so far starts with (fa440700) */
#define USSE2_TASK_START "fa440700"

unsigned
sgx544_nop_task(uint32_t out[SGX544_NOP_TASK_WORDS])
{
   if (!usse2(out, USSE2_TASK_START) || !usse2(out + 2, "nop [end]"))
      return 0;
   return SGX544_NOP_TASK_WORDS;
}

unsigned
sgx544_clear_program(uint32_t argb, uint32_t out[SGX544_CLEAR_PROGRAM_WORDS])
{
   unsigned n = 0;

   if (!usse2(out + n, USSE2_TASK_START))
      return 0;
   n += 2;
   if (!usse2(out + n, "limm o0, #%u", argb))
      return 0;
   n += 2;
   if (!sgx544_nop_task(out + n))
      return 0;
   n += SGX544_NOP_TASK_WORDS;
   for (unsigned i = 0; i < SGX544_CLEAR_PROGRAM_TAIL_NOPS; i++, n += 2)
      if (!usse2(out + n, "nop"))
         return 0;
   return n;
}

/* fa440700, limm r0..r<n-1> [skipinv], then the emit's two words */
static unsigned
emit_task(const uint32_t *r, unsigned nr, uint32_t lo, uint32_t hi, uint32_t *out)
{
   unsigned n = 0;

   if (!usse2(out, USSE2_TASK_START))
      return 0;
   n += 2;
   for (unsigned i = 0; i < nr; i++, n += 2)
      if (!usse2(out + n, "limm r%u, #%u [skipinv]", i, r[i]))
         return 0;
   out[n++] = lo;
   out[n++] = hi;
   return n;
}

unsigned
sgx544_eot_task(uint32_t dst_va, unsigned w, unsigned h, uint32_t out[SGX544_EOT_TASK_WORDS])
{
   const uint32_t r[SGX544_EOT_REGS] = {
      SGX544_EOT_R0_RAW_RENDER_LAYOUT |
         FIELD_PREP(SGX544_EOT_R0_CHAN_MASK, SGX544_EOT_R0_CHAN_VAL_RGBA),
      dst_va,
      SGX544_EOT_R2_RAW_RENDER,
      0,
      0,
      FIELD_PREP(SGX544_EOT_R5_WIDTH_MASK, w - 1) | FIELD_PREP(SGX544_EOT_R5_HEIGHT_MASK, h - 1),
   };
   uint32_t lo = (SGX544_EMIT_LO_RAW_EVENT & ~(SGX544_EMIT_LO_L_MASK | SGX544_EMIT_LO_RPT_MASK)) |
                 FIELD_PREP(SGX544_EMIT_LO_L_MASK, SGX544_EMIT_LO_L_VAL_PBE);
   uint32_t hi = (SGX544_EMIT_HI_RAW_EVENT & SGX544_EMIT_HI_KEEP_MASK) |
                 FIELD_PREP(SGX544_EMIT_HI_LOW_MASK, SGX544_EMIT_HI_LOW_VAL_PBE);

   return emit_task(r, SGX544_EOT_REGS, lo, hi, out);
}

unsigned
sgx544_eor_task(uint32_t out[SGX544_EOR_TASK_WORDS])
{
   static const uint32_t r[SGX544_EOR_REGS] = {0, 0};

   return emit_task(r, SGX544_EOR_REGS, SGX544_EOR_EMIT_LO_RAW, SGX544_EOR_EMIT_HI_RAW, out);
}

/* ------------------------------------------------- background and tiles */

void
sgx544_bg_block(uint32_t secondary_va, uint32_t pctl, uint32_t primary_va, unsigned w,
                unsigned h, uint32_t out[SGX544_BG_WORDS])
{
   memset(out, 0, SGX544_BG_WORDS * sizeof(*out));
   out[SGX544_BG_SECONDARY_WORD] = sgx544_pds_state_word(secondary_va);
   out[SGX544_BG_PCTL_WORD] = pctl;
   out[SGX544_BG_PRIMARY_WORD] = sgx544_pds_state_word(primary_va);
   out[SGX544_BG_ONE_A_WORD] = SGX544_F32_RAW_ONE;
   out[SGX544_BG_ONE_B_WORD] = SGX544_F32_RAW_ONE;
   out[SGX544_BG_W10_WORD] = SGX544_BG_W10_RAW;
   out[SGX544_BG_W15_WORD] = SGX544_BG_W15_RAW;
   out[SGX544_BG_W16_WORD] = SGX544_BG_W16_RAW;
   out[SGX544_BG_WIDTH_WORD] = FIELD_PREP(SGX544_BG_WIDTH_MASK, w + SGX544_BG_SIZE_BIAS_PX) |
                               SGX544_BG_WIDTH_B4_FLAG;
   out[SGX544_BG_HEIGHT_WORD] = FIELD_PREP(SGX544_BG_HEIGHT_MASK, h + SGX544_BG_SIZE_BIAS_PX);
   out[SGX544_BG_W21_WORD] = SGX544_BG_W21_RAW;
}

bool
sgx544_region_array(unsigned tiles_x, unsigned tiles_y, uint32_t stream_base,
                    uint32_t request_base, uint32_t out[SGX544_RGN_WORDS])
{
   const unsigned coord = SGX544_TILE_PX / SGX544_RGN_COORD_PX;
   uint32_t soff = stream_base - request_base;
   int last = -1;

   if (!tiles_x || !tiles_y || tiles_x > SGX544_RGN_COLS_MAX || tiles_y > SGX544_RGN_ROWS_MAX)
      return false;
   memset(out, 0, SGX544_RGN_WORDS * sizeof(*out));
   for (unsigned i = 0; i < SGX544_RGN_ENTRIES; i++) {
      unsigned half = i / SGX544_RGN_HALF_ENTRIES, j = i % SGX544_RGN_HALF_ENTRIES;
      unsigned x = j % SGX544_RGN_HALF_COLS + SGX544_RGN_HALF_COLS * half;
      unsigned y = j / SGX544_RGN_HALF_COLS;
      uint32_t *e = out + SGX544_RGN_ENTRY_WORDS * i;

      e[0] = FIELD_PREP(SGX544_RGN_W0_X_MASK, x * coord) |
             FIELD_PREP(SGX544_RGN_W0_Y_MASK, y * coord) |
             (y >= SGX544_RGN_ROW_HALF ? SGX544_RGN_W0_Y_HIGH_FLAG : 0) |
             (half ? SGX544_RGN_W0_X_HIGH_FLAG : 0);
      if (x >= tiles_x || y >= tiles_y) {
         e[0] |= SGX544_RGN_W0_OUTSIDE_FLAG;
      } else {
         e[SGX544_RGN_W1_WORD] = soff;
         soff += SGX544_STREAM_STRIDE_BYTES;
         last = i;
      }
   }
   /* a 3D-only render's marks; a TA pass rewrites them itself */
   out[0] |= SGX544_RGN_W0_FIRST_FLAG;
   out[SGX544_RGN_ENTRY_WORDS * last] |= SGX544_RGN_W0_B31_FLAG | SGX544_RGN_W0_B28_FLAG;
   return true;
}

void
sgx544_stream(uint32_t isp_va, uint32_t request_base, uint32_t out[SGX544_STREAM_WORDS])
{
   out[0] = SGX544_STREAM_RAW_HEAD;
   out[1] = SGX544_STREAM_RAW_OBJ_ENTRY;
   out[2] = SGX544_STREAM_PTR_B26_FLAG |
            FIELD_PREP(SGX544_STREAM_PTR_DWORDS_MASK, (isp_va - request_base) / sizeof(uint32_t));
   out[3] = SGX544_STREAM_RAW_TERMINATE;
}

static uint32_t
vtx_coord(float px)
{
   return SGX544_OBJ_VTX_BIAS + (uint32_t)(px * SGX544_OBJ_VTX_SUBPIXELS);
}

bool
sgx544_object(const uint32_t pds_words[SGX544_OBJ_PDS_WORDS], unsigned temps, uint32_t colour,
              const struct sgx544_vertex v[SGX544_OBJ_VERTICES], uint32_t out[SGX544_OBJ_WORDS])
{
   unsigned n = 0;

   memcpy(out, pds_words, SGX544_OBJ_PDS_WORDS * sizeof(*out));
   /* the object's task takes its window from its own word 1 */
   if (!sgx544_pctl_window(pds_words[SGX544_OBJ_PCTL_WORD], temps, &out[SGX544_OBJ_PCTL_WORD]))
      return false;
   n = SGX544_OBJ_PDS_WORDS;
   for (unsigned i = 0; i < SGX544_OBJ_VERTICES; i++) {
      out[n++] = SGX544_F32_RAW_ONE; /* 1/w: a host-written vertex has w 1 */
      out[n++] = colour;
   }
   out[n++] = SGX544_OBJ_ISP_RAW_A_CLEAR;
   out[n++] = SGX544_OBJ_ISP_RAW_B_CLEAR;
   out[n++] = SGX544_OBJ_ISP_RAW_C_CLEAR;
   out[n++] = SGX544_OBJ_FMT_RHW_FLAG |
              FIELD_PREP(SGX544_OBJ_FMT_WORDS_MASK, SGX544_OBJ_TSP_WORDS);
   out[n++] = SGX544_OBJ_SETS_COLOUR_FLAG;
   for (unsigned i = 0; i < SGX544_OBJ_VERTICES; i++) {
      out[n++] = FIELD_PREP(SGX544_OBJ_VTX_X_MASK, vtx_coord(v[i].x)) |
                 FIELD_PREP(SGX544_OBJ_VTX_Y_MASK, vtx_coord(v[i].y));
      out[n++] = f32_bits(v[i].z);
   }
   assert(n == SGX544_OBJ_WORDS);
   return true;
}

/* -------------------------------------------------------------- a frame */

static unsigned
tiles(unsigned px)
{
   return (px + SGX544_TILE_PX - 1) / SGX544_TILE_PX;
}

bool
sgx544_frame_supported(const struct sgx_core *core)
{
   mesa_loge("sgx: %s: frames need the TA stage (sgx_frame544.c, sgx544_frame_ta), which is "
             "being brought up; nothing is recorded on this core yet",
             core ? core->name : "SGX544");
   return false;
}

int
sgx544_frame_ta(struct sgx544_frame *f)
{
   (void)f;
   mesa_loge("sgx: SGX544: the TA stage (a VDM stream of the draws' vertex programs and "
             "state, DRM_POWERVR_SGX_EXT_SGX544_TA) is not brought up yet");
   return -ENOTSUP;
}

int
sgx544_frame_3d(struct sgx544_frame *f)
{
   unsigned tx = tiles(f->width), ty = tiles(f->height);
   uint32_t pctl;

   if (!f->width || !f->height || tx > SGX544_RGN_COLS_MAX || ty > SGX544_RGN_ROWS_MAX)
      return -E2BIG;
   /* the background: the secondary runs fa440700; nop [end], the primary
    * the clear's pixel task, which uses no temporaries */
   if (!sgx544_nop_task(f->nop) || !sgx544_clear_program(f->clear_argb, f->pixel) ||
       !sgx544_eot_task(f->va.target, f->width, f->height, f->eot) ||
       !sgx544_eor_task(f->eor))
      return -EINVAL;
   sgx544_secondary(sgx544_doutu_w0(&f->code, f->va.use_nop, 0), f->secondary);
   sgx544_primary_untextured(sgx544_doutu_w0(&f->code, f->va.use_pixel, 0), f->primary);
   if (!sgx544_pctl(0, &pctl))
      return -E2BIG;
   sgx544_bg_block(f->va.pds_secondary, pctl, f->va.pds_primary, f->width, f->height, f->bg);
   sgx544_pixel_event(sgx544_doutu_w0(&f->code, f->va.use_eot, SGX544_EOT_TEMPS),
                      sgx544_doutu_w0(&f->code, f->va.use_eor, SGX544_EOR_REGS),
                      f->pixel_event);
   if (!sgx544_region_array(tx, ty, f->va.streams, sgx544_req_base(f->va.bg_block), f->rgn))
      return -E2BIG;
   f->job = (struct sgxws_sgx544_job){
      .bg_block = f->va.bg_block,
      .pixel_event = f->va.pds_event,
      .pixel_event_rows = SGX544_PE_ROWS,
      .region_headers = f->va.region_headers,
      .last_tile_x = tx - 1,
      .last_tile_y = ty - 1,
      .bg_depth = 1.0f,
      .vdm = f->vdm,
      .width = f->width,
      .height = f->height,
   };
   return 0;
}

int
sgx544_frame_clear_objects(struct sgx544_frame *f)
{
   const struct sgx544_vertex tri[SGX544_OBJ_VERTICES] = {
      {0, 0, 1.0f},
      {SGX544_OBJ_CLEAR_TRI_PX, 0, 1.0f},
      {0, SGX544_OBJ_CLEAR_TRI_PX, 1.0f},
   };
   uint32_t base = sgx544_req_base(f->va.bg_block);
   uint32_t isp = f->va.object + SGX544_OBJ_ISP_FIRST_WORD * sizeof(uint32_t);

   /* the object runs the background's programs: its PDS words are the
    * block's, its window sized for the clear's task */
   if (!sgx544_object(f->bg, 0, f->clear_argb, tri, f->object))
      return -E2BIG;
   f->n_streams = tiles(f->width) * tiles(f->height);
   memset(f->streams, 0, sizeof(f->streams));
   for (unsigned k = 0; k < f->n_streams; k++)
      sgx544_stream(isp, base, f->streams + k * SGX544_STREAM_STRIDE_WORDS);
   return 0;
}
