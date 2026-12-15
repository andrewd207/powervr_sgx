/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * sgx_frame544.c's words against the reference client's, for a 64x64 clear
 * (2 x 2 tiles of 32). Every golden array is what a code path of
 * drm/tests/powervr_sgx_blit.c (the blit) builds for the same frame, with
 * tools/tex/sgxtex.c where the blit calls it; each array names its path.
 * The blit line they come from, piece by piece:
 *
 *   powervr_sgx_blit -c -b pctl --ta=wk=1,r3d=1,arr=2,st=2,notA=1 \
 *       --copy --pe3=r0a=0x310000,r4a=0,loa=0x03200082,hia=0xfb200002
 *
 * (the 3D-only render; the pixel event and its end-of-render task are
 * --copy's, the end-of-tile task the render form), with the clear's pixel
 * task and primary program from `-c -t 0 --pix=8`, the blit's limm o0
 * clear, in place of --copy's sampled one.
 *
 * A word that holds a device address depends on where the buffers land, so
 * it is compared under a mask (0 in the golden array, its bit clear in the
 * mask array), and checked apart against the blit's formula for the
 * addresses the test chose.
 */
#include <stdio.h>
#include <string.h>

#include "sgx_frame544.h"

static int failures;

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* The words of got against want, skipping the words whose skip bit is set. */
static void
compare(const char *what, const uint32_t *got, unsigned n_got, const uint32_t *want,
        unsigned n_want, const uint64_t *skip)
{
   if (n_got != n_want) {
      printf("FAIL %s: %u words, want %u\n", what, n_got, n_want);
      failures++;
      return;
   }
   for (unsigned i = 0; i < n_want; i++) {
      if (skip && (skip[i / 64] >> (i % 64) & 1))
         continue;
      if (got[i] != want[i]) {
         printf("FAIL %s: word %u is %08x, want %08x\n", what, i, got[i], want[i]);
         failures++;
         return;
      }
   }
   printf("ok   %s (%u words)\n", what, n_want);
}

static void
check(const char *what, uint32_t got, uint32_t want)
{
   if (got != want) {
      printf("FAIL %s: %08x, want %08x\n", what, got, want);
      failures++;
   } else {
      printf("ok   %s\n", what);
   }
}

/* ---- the addresses the test places the frame at (only masked words and
 * the formula checks depend on them) ---- */

#define T_BG_BLOCK      0x10123000u
#define T_BLOCK         0x10140000u /* the blit's ta_blk: headers at +0 */
#define T_STREAMS       (T_BLOCK + 0x3800u)
#define T_OBJECT        (T_BLOCK + 0x4800u)
#define T_PDS_SEC       0x2e001000u
#define T_PDS_EVENT     0x2e001040u
#define T_PDS_PRI       0x2e002000u
#define T_USE_HEAP      0x37000000u
#define T_USE_NOP       0x370000c0u
#define T_USE_PIXEL     0x37021000u
#define T_USE_EOT       0x37000200u
#define T_USE_EOR       0x37000300u
#define T_TARGET        0x10200000u
#define T_COLOUR        0xff00ff00u /* the blit's CLEAR_COLOUR */
#define T_SIZE_PX       64u
#define T_WINDOW_LOG2   19u

static const struct sgx544_code_heap t_code = {
   .base = T_USE_HEAP, .window_log2 = T_WINDOW_LOG2, .base_index = 0,
};

/* ---- golden words ---- */

/* sgxtex_blit_bg() under the blit's set_core() for the SGX544 with
 * -b pctl (word 1 0x0801e000, which pctl_window_sized() leaves as it is for
 * a task of no temporaries); words 0 and 2 are addresses. */
static const uint32_t gold_bg[SGX544_BG_WORDS] = {
   0x00000000, 0x0801e000, 0x00000000, 0x00000000,
   0x00000000, 0x3f800000, 0x00000000, 0x00000000,
   0x3f800000, 0x00000000, 0x00000202, 0x00000000,
   0x00000000, 0x00000000, 0x00000000, 0x00100000,
   0x00001000, 0x00000000, 0x10400010, 0x00000000,
   0x00104000, 0x00001000, 0x00000000, 0x00000000,
};
static const uint64_t skip_bg[1] = {0x5};

/* programs() and secondary(): sgxtex_xctx_secondary() laid out in one
 * 2-dword row; word 0 the nop task's DOUTU word 0. */
static const uint32_t gold_secondary[SGX544_SECONDARY_WORDS] = {
   0x00000000, 0x00000004, 0x00000000, 0x00000000,
   0x070001a5, 0xaf000000,
};
static const uint64_t skip_word0[1] = {0x1};

/* submit() with clr and primary(): sgxtex_clear_pixel_program_temps(use, 0)
 * laid out in three rows, its four code words after. */
static const uint32_t gold_primary[SGX544_PRIMARY_WORDS] = {
   0x00000000, 0x00000004, 0x00000000, 0x00000000,
   0x00000000, 0x00000000, 0x00000000, 0x00000000,
   0x00000000, 0x00000000, 0x00000000, 0x00000000,
   0x070001a5, 0xaf000000, 0x00000000, 0x00000000,
};

/* programs(): the nop task, sgxtex_usse2_nop(w, 1) (no -N). */
static const uint32_t gold_nop[SGX544_NOP_TASK_WORDS] = {
   0x00000000, 0xfa440700, 0x00000000, 0xf8040140,
};

/* usse2_clear() with --pix=8 (b3: fa440700 first): limm o0, #0xff00ff00,
 * sgxtex_usse2_nop(w, 1), then its 16 nops. */
static const uint32_t gold_clear[SGX544_CLEAR_PROGRAM_WORDS] = {
   0x00000000, 0xfa440700, 0x0000ff00, 0xfc23f181,
   0x00000000, 0xfa440700, 0x00000000, 0xf8040140,
   0x00000000, 0xf8000140, 0x00000000, 0xf8000140,
   0x00000000, 0xf8000140, 0x00000000, 0xf8000140,
   0x00000000, 0xf8000140, 0x00000000, 0xf8000140,
   0x00000000, 0xf8000140, 0x00000000, 0xf8000140,
   0x00000000, 0xf8000140, 0x00000000, 0xf8000140,
   0x00000000, 0xf8000140, 0x00000000, 0xf8000140,
   0x00000000, 0xf8000140, 0x00000000, 0xf8000140,
   0x00000000, 0xf8000140, 0x00000000, 0xf8000140,
};

/* eot_emit_words() (-5) with its defaults for a 64x64 target, the same
 * words as pe3_task() for --pe3's task A with bare=1 and the keys above:
 * r0 EOT_R0_RENDER, r1 the destination (an address: words 4-5), r2 0x1f,
 * r3 0, r4 0, r5 63 | 63 << 12, then eot_emit_word(). */
static const uint32_t gold_eot[SGX544_EOT_TASK_WORDS] = {
   0x00000000, 0xfa440700, 0x00110000, 0xfca00010,
   0x00000000, 0x00000000, 0x0040001f, 0xfca00000,
   0x00600000, 0xfca00000, 0x00800000, 0xfca00000,
   0x00a3f03f, 0xfca00000, 0x03200082, 0xfb200002,
};
static const uint64_t skip_eot[1] = {0x30};

/* pe3_task() for task B with copy_defaults()' COPY_TASKS_KEYS: bare=1,
 * r0b=0, r1b=0, nrb=2, lob=0x81200000, hib=0xfb260000. */
static const uint32_t gold_eor[SGX544_EOR_TASK_WORDS] = {
   0x00000000, 0xfa440700, 0x00000000, 0xfca00000,
   0x00200000, 0xfca00000, 0x81200000, 0xfb260000,
};

/* copy_words[]: words 0 and 4 (COPY_A) the end-of-tile task's DOUTU word 0,
 * word 2 (COPY_B) the end-of-render task's, both addresses. */
static const uint32_t gold_pixel_event[SGX544_PE_WORDS] = {
   0x00000000, 0x00000000, 0x00000000, 0x00000000,
   0x00000000, 0x00000000, 0x00020000, 0xfffeffff,
   0x00000100, 0x00030000, 0x00020000, 0x00000000,
   0x93800003, 0x07020185, 0xaf000000, 0x94000006,
   0x07040185, 0xaf000000, 0xcf088230, 0x87600000,
   0xcf800630, 0xc7600830, 0x10000a60, 0x07600b05,
   0xaf000000,
};
static const uint64_t skip_pixel_event[1] = {0x15};

/* ta_build() with arr=2 (the first and last marks), st=2 (one stream per
 * inside tile, 64 bytes apart), nx = ny = 2. Word 1 of each inside entry
 * (entries 0, 1, 4, 5) is its stream's offset from the request base. */
static const uint32_t gold_rgn[SGX544_RGN_WORDS] = {
   0x04000000, 0x00000000, 0x00000000, 0x00020000, 0x00000000, 0x00000000,
   0x00040200, 0x00000000, 0x00000000, 0x00060200, 0x00000000, 0x00000000,
   0x00000002, 0x00000000, 0x00000000, 0x90020002, 0x00000000, 0x00000000,
   0x00040202, 0x00000000, 0x00000000, 0x00060202, 0x00000000, 0x00000000,
   0x00000204, 0x00000000, 0x00000000, 0x00020204, 0x00000000, 0x00000000,
   0x00040204, 0x00000000, 0x00000000, 0x00060204, 0x00000000, 0x00000000,
   0x00000206, 0x00000000, 0x00000000, 0x00020206, 0x00000000, 0x00000000,
   0x00040206, 0x00000000, 0x00000000, 0x00060206, 0x00000000, 0x00000000,
   0x00001208, 0x00000000, 0x00000000, 0x00021208, 0x00000000, 0x00000000,
   0x00041208, 0x00000000, 0x00000000, 0x00061208, 0x00000000, 0x00000000,
   0x0000120a, 0x00000000, 0x00000000, 0x0002120a, 0x00000000, 0x00000000,
   0x0004120a, 0x00000000, 0x00000000, 0x0006120a, 0x00000000, 0x00000000,
   0x0000120c, 0x00000000, 0x00000000, 0x0002120c, 0x00000000, 0x00000000,
   0x0004120c, 0x00000000, 0x00000000, 0x0006120c, 0x00000000, 0x00000000,
   0x0000120e, 0x00000000, 0x00000000, 0x0002120e, 0x00000000, 0x00000000,
   0x0004120e, 0x00000000, 0x00000000, 0x0006120e, 0x00000000, 0x00000000,
   0x00082200, 0x00000000, 0x00000000, 0x000a2200, 0x00000000, 0x00000000,
   0x000c2200, 0x00000000, 0x00000000, 0x000e2200, 0x00000000, 0x00000000,
   0x00082202, 0x00000000, 0x00000000, 0x000a2202, 0x00000000, 0x00000000,
   0x000c2202, 0x00000000, 0x00000000, 0x000e2202, 0x00000000, 0x00000000,
   0x00082204, 0x00000000, 0x00000000, 0x000a2204, 0x00000000, 0x00000000,
   0x000c2204, 0x00000000, 0x00000000, 0x000e2204, 0x00000000, 0x00000000,
   0x00082206, 0x00000000, 0x00000000, 0x000a2206, 0x00000000, 0x00000000,
   0x000c2206, 0x00000000, 0x00000000, 0x000e2206, 0x00000000, 0x00000000,
   0x00083208, 0x00000000, 0x00000000, 0x000a3208, 0x00000000, 0x00000000,
   0x000c3208, 0x00000000, 0x00000000, 0x000e3208, 0x00000000, 0x00000000,
   0x0008320a, 0x00000000, 0x00000000, 0x000a320a, 0x00000000, 0x00000000,
   0x000c320a, 0x00000000, 0x00000000, 0x000e320a, 0x00000000, 0x00000000,
   0x0008320c, 0x00000000, 0x00000000, 0x000a320c, 0x00000000, 0x00000000,
   0x000c320c, 0x00000000, 0x00000000, 0x000e320c, 0x00000000, 0x00000000,
   0x0008320e, 0x00000000, 0x00000000, 0x000a320e, 0x00000000, 0x00000000,
   0x000c320e, 0x00000000, 0x00000000, 0x000e320e, 0x00000000, 0x00000000,
};
/* word 1 of entries 0, 1, 4 and 5: words 1, 4, 13, 16 */
static const uint64_t skip_rgn[3] = {(1ull << 1) | (1ull << 4) | (1ull << 13) | (1ull << 16)};
static const unsigned rgn_inside[] = {0, 1, 4, 5};

/* submit() with --ta st=2: the stream; word 2 names the object's ISP words. */
static const uint32_t gold_stream[SGX544_STREAM_WORDS] = {
   0x80000002, 0x4488ffff, 0x00000000, 0xc0000000,
};
static const uint64_t skip_stream[1] = {0x4};

/* submit() with --ta st=2: the object, defaults (two TSP words per vertex,
 * 1.0 and the colour 0xff4080bf; the clear's ISP words; format 0x42; sets
 * 0x40000000; (0,0) (128,0) (0,128) at z 1.0). Words 0 and 2 are the
 * block's PDS addresses; word 1 the block's 0x0801e000. */
static const uint32_t gold_object[SGX544_OBJ_WORDS] = {
   0x00000000, 0x0801e000, 0x00000000, 0x3f800000,
   0xff4080bf, 0x3f800000, 0xff4080bf, 0x3f800000,
   0xff4080bf, 0x01d00200, 0x0000f000, 0x4a304a30,
   0x00000042, 0x40000000, 0x40004000, 0x3f800000,
   0x48004000, 0x3f800000, 0x40004800, 0x3f800000,
};
#define OBJ_TSP_COLOUR_DEFAULT 0xff4080bfu /* the blit's OBJ_TSP_COLOUR_RAW_DEFAULT */

/* ---- the blit's address formulas ---- */

/* sgxtex_doutu() with doutu_offset_bytes, the SGX544's */
static uint32_t
blit_doutu(uint32_t use, unsigned temps)
{
   uint32_t off = use - T_USE_HEAP, in = off & ((1u << T_WINDOW_LOG2) - 1);

   return ((temps + 3) >> 2) << 24 | off >> T_WINDOW_LOG2 | (in & ~7u) << 4;
}

/* ---- one test per builder ---- */

static void
test_words(void)
{
   uint32_t w[SGX544_RGN_WORDS], pctl;
   const struct sgx544_vertex tri[3] = {{0, 0, 1}, {128, 0, 1}, {0, 128, 1}};
   uint32_t base = sgx544_req_base(T_BG_BLOCK);
   unsigned n;

   check("request base: the block's 1 MiB", base, T_BG_BLOCK & 0xfff00000u);
   check("PDS state word: address >> 4", sgx544_pds_state_word(T_PDS_PRI), T_PDS_PRI >> 4);
   check("DOUTU word 0 (sgxtex_doutu)", sgx544_doutu_w0(&t_code, T_USE_PIXEL, 0),
         blit_doutu(T_USE_PIXEL, 0));
   check("DOUTU word 0, 8 temps", sgx544_doutu_w0(&t_code, T_USE_EOT, 8),
         blit_doutu(T_USE_EOT, 8));
   check("DOUTU src1 row 0 (sgxtex_doutu_movs)", sgx544_pds_doutu(0), 0x070001a5);

   /* pctl_window_sized() */
   check("pctl, no temps", sgx544_pctl(0, &pctl) ? pctl : 0, 0x0801e000);
   check("pctl, 8 temps (the probe's 0x1801e000)", sgx544_pctl(8, &pctl) ? pctl : 0, 0x1801e000);
   check("pctl, 15 temps refused", sgx544_pctl(15, &pctl), 0);

   sgx544_bg_block(T_PDS_SEC, 0x0801e000, T_PDS_PRI, T_SIZE_PX, T_SIZE_PX, w);
   compare("background block", w, SGX544_BG_WORDS, gold_bg, ARRAY_LEN(gold_bg), skip_bg);
   check("background word 0", w[0], T_PDS_SEC >> 4);
   check("background word 2", w[2], T_PDS_PRI >> 4);

   n = sgx544_secondary(blit_doutu(T_USE_NOP, 0), w);
   compare("secondary", w, n, gold_secondary, ARRAY_LEN(gold_secondary), skip_word0);
   n = sgx544_primary_untextured(blit_doutu(T_USE_PIXEL, 0), w);
   compare("primary", w, n, gold_primary, ARRAY_LEN(gold_primary), skip_word0);
   check("primary word 0", w[0], blit_doutu(T_USE_PIXEL, 0));

   n = sgx544_nop_task(w);
   compare("nop task", w, n, gold_nop, ARRAY_LEN(gold_nop), NULL);
   n = sgx544_clear_program(T_COLOUR, w);
   compare("clear program", w, n, gold_clear, ARRAY_LEN(gold_clear), NULL);

   n = sgx544_eot_task(T_TARGET, T_SIZE_PX, T_SIZE_PX, w);
   compare("end-of-tile task", w, n, gold_eot, ARRAY_LEN(gold_eot), skip_eot);
   /* sgxtex_usse2_limm(r1, dst) | skipinv */
   check("end-of-tile r1 low", w[4], (T_TARGET & 0x1fffff) | 1u << 21);
   check("end-of-tile r1 high",
         w[5], 0xfca00000u | ((T_TARGET >> 21) & 0x1f) << 4 | (T_TARGET >> 26) << 12);
   n = sgx544_eor_task(w);
   compare("end-of-render task", w, n, gold_eor, ARRAY_LEN(gold_eor), NULL);

   n = sgx544_pixel_event(blit_doutu(T_USE_EOT, 8), blit_doutu(T_USE_EOR, 8), w);
   compare("pixel event", w, n, gold_pixel_event, ARRAY_LEN(gold_pixel_event),
           skip_pixel_event);
   check("pixel event word 0", w[0], blit_doutu(T_USE_EOT, 8));
   check("pixel event word 2", w[2], blit_doutu(T_USE_EOR, 8));
   check("pixel event word 4", w[4], blit_doutu(T_USE_EOT, 8));

   check("region array, 2 x 2", sgx544_region_array(2, 2, T_STREAMS, base, w), 1);
   compare("region array", w, SGX544_RGN_WORDS, gold_rgn, ARRAY_LEN(gold_rgn), skip_rgn);
   for (unsigned k = 0; k < ARRAY_LEN(rgn_inside); k++)
      check("region entry's stream (block + 0x3800 + 64k - base)",
            w[SGX544_RGN_ENTRY_WORDS * rgn_inside[k] + 1], T_STREAMS + 64 * k - base);
   check("region array, 9 columns refused", sgx544_region_array(9, 1, T_STREAMS, base, w), 0);

   sgx544_stream(T_OBJECT + SGX544_OBJ_ISP_FIRST_WORD * 4, base, w);
   compare("stream", w, SGX544_STREAM_WORDS, gold_stream, ARRAY_LEN(gold_stream), skip_stream);
   /* 0x04000000 | (ta_blk + 0x4800 + isp_at * 4 - base) / 4, isp_at 9 */
   check("stream word 2", w[2], 0x04000000u | (T_OBJECT + 9 * 4 - base) / 4);

   {
      const uint32_t pds[3] = {T_PDS_SEC >> 4, 0x0801e000, T_PDS_PRI >> 4};
      uint64_t skip_obj = 0x5;

      check("object", sgx544_object(pds, 0, OBJ_TSP_COLOUR_DEFAULT, tri, w), 1);
      compare("object words", w, SGX544_OBJ_WORDS, gold_object, ARRAY_LEN(gold_object),
              &skip_obj);
      check("object word 0", w[0], pds[0]);
      check("object word 2", w[2], pds[2]);
   }
}

/* ---- the whole frame ---- */

static void
test_frame(void)
{
   struct sgx544_frame f = {
      .width = T_SIZE_PX, .height = T_SIZE_PX, .clear_argb = T_COLOUR, .code = t_code,
      .va = {
         .bg_block = T_BG_BLOCK, .region_headers = T_BLOCK, .streams = T_STREAMS,
         .object = T_OBJECT, .pds_secondary = T_PDS_SEC, .pds_primary = T_PDS_PRI,
         .pds_event = T_PDS_EVENT, .use_nop = T_USE_NOP, .use_pixel = T_USE_PIXEL,
         .use_eot = T_USE_EOT, .use_eor = T_USE_EOR, .target = T_TARGET,
      },
   };
   uint32_t base = T_BG_BLOCK & 0xfff00000u;
   uint64_t skip_obj = 0x5;
   uint32_t obj[SGX544_OBJ_WORDS];

   check("frame: the TA stage refuses", sgx544_frame_ta(&f) < 0, 1);
   check("frame: the 3D stage", sgx544_frame_3d(&f), 0);
   check("frame: clear objects", sgx544_frame_clear_objects(&f), 0);
   compare("frame background", f.bg, SGX544_BG_WORDS, gold_bg, ARRAY_LEN(gold_bg), skip_bg);
   check("frame background word 0", f.bg[0], T_PDS_SEC >> 4);
   check("frame background word 2", f.bg[2], T_PDS_PRI >> 4);
   compare("frame secondary", f.secondary, SGX544_SECONDARY_WORDS, gold_secondary,
           ARRAY_LEN(gold_secondary), skip_word0);
   check("frame secondary word 0", f.secondary[0], blit_doutu(T_USE_NOP, 0));
   compare("frame primary", f.primary, SGX544_PRIMARY_WORDS, gold_primary,
           ARRAY_LEN(gold_primary), skip_word0);
   check("frame primary word 0", f.primary[0], blit_doutu(T_USE_PIXEL, 0));
   compare("frame nop task", f.nop, SGX544_NOP_TASK_WORDS, gold_nop, ARRAY_LEN(gold_nop), NULL);
   compare("frame clear program", f.pixel, SGX544_CLEAR_PROGRAM_WORDS, gold_clear,
           ARRAY_LEN(gold_clear), NULL);
   compare("frame end-of-tile task", f.eot, SGX544_EOT_TASK_WORDS, gold_eot,
           ARRAY_LEN(gold_eot), skip_eot);
   compare("frame end-of-render task", f.eor, SGX544_EOR_TASK_WORDS, gold_eor,
           ARRAY_LEN(gold_eor), NULL);
   compare("frame pixel event", f.pixel_event, SGX544_PE_WORDS, gold_pixel_event,
           ARRAY_LEN(gold_pixel_event), skip_pixel_event);
   /* the tasks' temporaries: 6 (r0-r5) and 2 (r0-r1), where the blit's
    * --pe3 gives each 8 */
   check("frame pixel event word 0", f.pixel_event[0], blit_doutu(T_USE_EOT, 6));
   check("frame pixel event word 2", f.pixel_event[2], blit_doutu(T_USE_EOR, 2));
   compare("frame region array", f.rgn, SGX544_RGN_WORDS, gold_rgn, ARRAY_LEN(gold_rgn),
           skip_rgn);
   for (unsigned k = 0; k < ARRAY_LEN(rgn_inside); k++)
      check("frame region entry's stream", f.rgn[SGX544_RGN_ENTRY_WORDS * rgn_inside[k] + 1],
            T_STREAMS + 64 * k - base);
   check("frame streams", f.n_streams, 4);
   for (unsigned k = 0; k < f.n_streams; k++) {
      compare("frame stream", f.streams + k * SGX544_STREAM_STRIDE_WORDS, SGX544_STREAM_WORDS,
              gold_stream, ARRAY_LEN(gold_stream), skip_stream);
      check("frame stream word 2", f.streams[k * SGX544_STREAM_STRIDE_WORDS + 2],
            0x04000000u | (T_OBJECT + 9 * 4 - base) / 4);
   }
   /* the object's colour is the frame's; the blit's default otherwise */
   memcpy(obj, gold_object, sizeof(obj));
   for (unsigned v = 0; v < SGX544_OBJ_VERTICES; v++)
      obj[SGX544_OBJ_PDS_WORDS + v * SGX544_OBJ_TSP_WORDS + 1] = T_COLOUR;
   compare("frame object", f.object, SGX544_OBJ_WORDS, obj, ARRAY_LEN(obj), &skip_obj);
   check("frame object word 0", f.object[0], f.bg[0]);
   check("frame object word 2", f.object[2], f.bg[2]);

   /* the job: the blit's submit() with r3d and -b tile32 */
   check("job background", f.job.bg_block, T_BG_BLOCK);
   check("job pixel event", f.job.pixel_event, T_PDS_EVENT);
   check("job pixel event rows (--pe3's 3)", f.job.pixel_event_rows, 3);
   check("job region headers", f.job.region_headers, T_BLOCK);
   check("job last tile x", f.job.last_tile_x, 1);
   check("job last tile y", f.job.last_tile_y, 1);
   check("job no TA", f.job.vdm, 0);
   check("job width", f.job.width, T_SIZE_PX);
}

int
main(void)
{
   test_words();
   test_frame();
   if (failures)
      printf("%d failed\n", failures);
   else
      printf("all passed\n");
   return failures ? 1 : 0;
}
