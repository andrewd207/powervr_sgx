/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * The SGX544's state words: the background block, the pixel control word,
 * the region array, the control streams and the object the 3D walks, the
 * end-of-tile task's registers, and the PDS instructions the frame's own
 * programs use. Every field is named per docs/NAMING.md; a word whose bits
 * are not understood is a _RAW_ value with a comment saying what is known.
 *
 * Sources: docs/porting/cores/sgx544-a31.md (the hardware runs), the blit
 * (drm/tests/powervr_sgx_blit.c), which builds each of these words for the
 * 3D-only render that writes 4096/4096 pixels on the tablet, and
 * tools/tex/sgxtex.c for the background block.
 */
#ifndef SGX544_WORDS_H
#define SGX544_WORDS_H

/* BIT(), GENMASK(), FIELD_PREP(), FIELD_GET() */
#include "sgx2_isa.h"

/* ---- addresses ---------------------------------------------------------- */

/*
 * The 3D request base: the background block's address rounded down to
 * 1 MiB. Stream offsets in the region array and object pointers in the
 * streams count from it.
 */
#define SGX544_REQ_BASE_ALIGN_BYTES        0x100000u

/* A PDS state word (background or object words 0 and 2): the program's
 * device address in 16-byte units, no rows field (sgx544-a31.md, "First
 * transfers"). */
#define SGX544_PDS_STATE_ADDR_MASK         GENMASK(27, 0)
#define SGX544_PDS_STATE_ADDR_UNIT_BYTES   16u

/* ---- the pixel control word (background word 1, object word 1) ---------- */

/*
 * b27-29: the pixel task's register window in units of four registers.
 * Temporaries count up from r0, the two primary attributes take the top
 * (pa0 at the window less two). Writes past the window are lost. A drawn
 * object's task takes its window from the object's own word 1, not the
 * background's (sgx544-a31.md, "The drawn object's register window").
 */
#define SGX544_PCTL_WINDOW_MASK            GENMASK(29, 27)
#define SGX544_PCTL_WINDOW_REGS_PER_UNIT   4u
#define SGX544_PCTL_WINDOW_UNITS_MAX       4u  /* 16 registers: the most run;
                                                  20-28 untried, b30 hung */
#define SGX544_PIXEL_TASK_PA_REGS          2u  /* pa0-pa1 at the window's top */
/* The word's other bits as every working render has them (0x0801e000 with
 * a window of one unit). Copied, not understood. */
#define SGX544_PCTL_RAW_OTHER              0x0001e000u

/* ---- the background block ----------------------------------------------- */

/*
 * 24 words (tools/tex/sgxtex.c sgxtex_blit_bg()): 0 the secondary PDS
 * program, 1 the pixel control word, 2 the primary PDS program, then the
 * rest of the background object as the transfer has it.
 */
#define SGX544_BG_WORDS                    24u
#define SGX544_BG_SECONDARY_WORD           0u
#define SGX544_BG_PCTL_WORD                1u
#define SGX544_BG_PRIMARY_WORD             2u
#define SGX544_BG_ONE_A_WORD               5u  /* 1.0f */
#define SGX544_BG_ONE_B_WORD               8u  /* 1.0f */
#define SGX544_BG_W10_WORD                 10u
#define SGX544_BG_W10_RAW                  0x00000202u /* copied, not understood */
#define SGX544_BG_W15_WORD                 15u
#define SGX544_BG_W15_RAW                  0x00100000u /* copied, not understood */
#define SGX544_BG_W16_WORD                 16u
#define SGX544_BG_W16_RAW                  0x00001000u /* copied, not understood */
#define SGX544_BG_W21_WORD                 21u
#define SGX544_BG_W21_RAW                  0x00001000u /* copied, not understood */
/*
 * Words 18 and 20 carry the target's size: word 18 is
 * ((w + 0x1000) * 0x100) << 8 | 0x10, word 20 (h + 0x1000) * 0x100. Read as
 * fields: b16-31 of word 18 and b8-23 of word 20 hold the size biased by
 * 0x1000, and b4 of word 18 is set (G: the formula is the blit's).
 */
#define SGX544_BG_WIDTH_WORD               18u
#define SGX544_BG_WIDTH_MASK               GENMASK(31, 16)
#define SGX544_BG_WIDTH_B4_SHIFT           4
#define SGX544_BG_WIDTH_B4_FLAG            BIT(SGX544_BG_WIDTH_B4_SHIFT)
#define SGX544_BG_HEIGHT_WORD              20u
#define SGX544_BG_HEIGHT_MASK              GENMASK(23, 8)
#define SGX544_BG_SIZE_BIAS_PX             0x1000u
#define SGX544_F32_RAW_ONE                 0x3f800000u /* 1.0f */

/* ---- the region array (the region headers the 3D walks) ----------------- */

/*
 * 64 entries of 12 bytes, 32-pixel tiles, x fastest in halves of four
 * columns: entry i is half i / 32 (columns 4-7 in the second), column
 * (i % 4) + 4 * half, row (i % 32) / 4. The TA rewrites the first and last
 * marks itself; a 3D-only render needs them set (sgx544-a31.md, RT15).
 */
#define SGX544_RGN_ENTRIES                 64u
#define SGX544_RGN_ENTRY_WORDS             3u
#define SGX544_RGN_HALF_ENTRIES            32u
#define SGX544_RGN_HALF_COLS               4u
#define SGX544_RGN_COLS_MAX                8u
#define SGX544_RGN_ROWS_MAX                8u
#define SGX544_RGN_ROW_HALF                4u  /* rows 4-7 carry Y_HIGH */
#define SGX544_TILE_PX                     32u /* the render's tiles */
#define SGX544_RGN_COORD_PX                16u /* the coordinates' unit */

/* Word 0. */
#define SGX544_RGN_W0_Y_MASK               GENMASK(3, 0)   /* row, 16-pixel units */
#define SGX544_RGN_W0_OUTSIDE_SHIFT        9   /* no stream: outside the target */
#define SGX544_RGN_W0_OUTSIDE_FLAG         BIT(SGX544_RGN_W0_OUTSIDE_SHIFT)
#define SGX544_RGN_W0_Y_HIGH_SHIFT         12  /* rows 4-7 */
#define SGX544_RGN_W0_Y_HIGH_FLAG          BIT(SGX544_RGN_W0_Y_HIGH_SHIFT)
#define SGX544_RGN_W0_X_HIGH_SHIFT         13  /* the second half, columns 4-7 */
#define SGX544_RGN_W0_X_HIGH_FLAG          BIT(SGX544_RGN_W0_X_HIGH_SHIFT)
#define SGX544_RGN_W0_X_MASK               GENMASK(19, 16) /* column, 16-pixel units */
#define SGX544_RGN_W0_FIRST_SHIFT          26  /* the first entry */
#define SGX544_RGN_W0_FIRST_FLAG           BIT(SGX544_RGN_W0_FIRST_SHIFT)
/* The last entry with a stream carries b28 and b31 together; what each
 * does alone is not known. */
#define SGX544_RGN_W0_B28_SHIFT            28
#define SGX544_RGN_W0_B28_FLAG             BIT(SGX544_RGN_W0_B28_SHIFT)
#define SGX544_RGN_W0_B31_SHIFT            31
#define SGX544_RGN_W0_B31_FLAG             BIT(SGX544_RGN_W0_B31_SHIFT)
/* Word 1: the tile's control stream, in bytes from the request base.
 * Word 2: 0. */
#define SGX544_RGN_W1_WORD                 1u

/* ---- the control streams ------------------------------------------------ */

/* One stream per tile inside the target, 64 bytes apart (sgx544-a31.md,
 * RT9-RT12). */
#define SGX544_STREAM_STRIDE_BYTES         64u
#define SGX544_STREAM_STRIDE_WORDS         16u
#define SGX544_STREAM_WORDS                4u
/* The first word of every working stream. Not understood. */
#define SGX544_STREAM_RAW_HEAD             0x80000002u
/* The object entry of the clear's one triangle. Not understood; other
 * triangle counts are not known. */
#define SGX544_STREAM_RAW_OBJ_ENTRY        0x4488ffffu
/* The object pointer: b26 set, the object's ISP words' offset in dwords
 * from the request base below it (the field's width is inferred). */
#define SGX544_STREAM_PTR_B26_SHIFT        26
#define SGX544_STREAM_PTR_B26_FLAG         BIT(SGX544_STREAM_PTR_B26_SHIFT)
#define SGX544_STREAM_PTR_DWORDS_MASK      GENMASK(25, 0)
/* The stream's end. */
#define SGX544_STREAM_RAW_TERMINATE        0xc0000000u

/* ---- the object (one triangle, host-written for the 3D-only render) ----- */

/*
 * The PDS state words (3: secondary, pixel control, primary), the TSP words
 * per vertex, the ISP words, the vertex format, the sets word, then x/y and
 * z per vertex.
 */
#define SGX544_OBJ_PDS_WORDS               3u
#define SGX544_OBJ_SECONDARY_WORD          0u
#define SGX544_OBJ_PCTL_WORD               1u
#define SGX544_OBJ_PRIMARY_WORD            2u
#define SGX544_OBJ_VERTICES                3u
#define SGX544_OBJ_TSP_WORDS               2u  /* 1/w, then the packed colour */
#define SGX544_OBJ_ISP_WORDS               3u
#define SGX544_OBJ_VTX_WORDS               2u  /* x/y, z */
#define SGX544_OBJ_WORDS                   (SGX544_OBJ_PDS_WORDS + \
                                            SGX544_OBJ_TSP_WORDS * SGX544_OBJ_VERTICES + \
                                            SGX544_OBJ_ISP_WORDS + 2u + \
                                            SGX544_OBJ_VTX_WORDS * SGX544_OBJ_VERTICES)
#define SGX544_OBJ_ISP_FIRST_WORD          (SGX544_OBJ_PDS_WORDS + \
                                            SGX544_OBJ_TSP_WORDS * SGX544_OBJ_VERTICES)
/* The clear's ISP words: the only depth and stencil state known. */
#define SGX544_OBJ_ISP_RAW_A_CLEAR         0x01d00200u
#define SGX544_OBJ_ISP_RAW_B_CLEAR         0x0000f000u
#define SGX544_OBJ_ISP_RAW_C_CLEAR         0x4a304a30u
/* The vertex format: b6 a 1/w first, the TSP word count below. */
#define SGX544_OBJ_FMT_RHW_SHIFT           6
#define SGX544_OBJ_FMT_RHW_FLAG            BIT(SGX544_OBJ_FMT_RHW_SHIFT)
#define SGX544_OBJ_FMT_WORDS_MASK          GENMASK(5, 0)
/* The sets word: b30 a packed colour after 1/w. */
#define SGX544_OBJ_SETS_COLOUR_SHIFT       30
#define SGX544_OBJ_SETS_COLOUR_FLAG        BIT(SGX544_OBJ_SETS_COLOUR_SHIFT)
/* A vertex's position: x << 16 | y, in 16ths of a pixel biased by 0x4000. */
#define SGX544_OBJ_VTX_X_MASK              GENMASK(31, 16)
#define SGX544_OBJ_VTX_Y_MASK              GENMASK(15, 0)
#define SGX544_OBJ_VTX_BIAS                0x4000u
#define SGX544_OBJ_VTX_SUBPIXELS           16u
/* The clear's triangle: (0,0) (128,0) (0,128), twice the 64x64 target. */
#define SGX544_OBJ_CLEAR_TRI_PX            128u

/* ---- PDS instructions (docs/PDS.md, the SGX544's MOVS) ------------------ */

#define SGX544_PDS_OP_MASK                 GENMASK(31, 28)
#define SGX544_PDS_OP_VAL_MOVS             0x0u
#define SGX544_PDS_OP_VAL_CMOV             0x1u  /* if p0: dst = src1 */
#define SGX544_PDS_OP_VAL_TEST             0x8u
#define SGX544_PDS_OP_VAL_BRA              0x9u
#define SGX544_PDS_OP_VAL_LOGIC            0xcu
#define SGX544_PDS_CC_MASK                 GENMASK(26, 24)
#define SGX544_PDS_CC_VAL_ALWAYS           7u
/* MOVS: the src2 row is b12-17 on the SGX544, so SW0 is b11 alone. */
#define SGX544_PDS_MOVS_SRC1_MASK          GENMASK(23, 18)
#define SGX544_PDS_MOVS_SRC2_MASK          GENMASK(17, 12)
#define SGX544_PDS_MOVS_SEL0_SHIFT         11
#define SGX544_PDS_MOVS_SEL0_FLAG          BIT(SGX544_PDS_MOVS_SEL0_SHIFT)
#define SGX544_PDS_MOVS_SEL1_MASK          GENMASK(10, 9)
#define SGX544_PDS_MOVS_SEL2_MASK          GENMASK(8, 7)
#define SGX544_PDS_MOVS_SEL3_MASK          GENMASK(6, 5)
#define SGX544_PDS_MOVS_DEST_MASK          GENMASK(4, 0)
#define SGX544_PDS_MOVS_DEST_VAL_DOUTU     5u
#define SGX544_PDS_MOVS_DEST_VAL_DOUTA     6u
/* MOVS src2 row 32: the input registers (the end-of-tile DOUTU must take
 * its third word from there, or the PBE holds after its first strip). */
#define SGX544_PDS_MOVS_SRC2_VAL_INPUTS    32u
/* The DOUTU selects that deliver their words: (0, 0, 3, 1) for a
 * secondary or primary, (0, 0, 3, 0) in the pixel event. */
#define SGX544_PDS_DOUTU_SEL2_VAL          3u
#define SGX544_PDS_DOUTU_SEL3_VAL_PRIMARY  1u
/* LOGIC (op 0xc): b27 and (1) or or (0); src1 in 16-bit halves, src2. */
#define SGX544_PDS_LOGIC_AND_SHIFT         27
#define SGX544_PDS_LOGIC_AND_FLAG          BIT(SGX544_PDS_LOGIC_AND_SHIFT)
#define SGX544_PDS_ALU_SRC1_MASK           GENMASK(23, 16)
#define SGX544_PDS_ALU_SRC2_MASK           GENMASK(15, 9)
#define SGX544_PDS_ALU_DST_MASK            GENMASK(8, 0)
/* BRA: b23 inverts the condition; the target counts code words from the
 * first. */
#define SGX544_PDS_BRA_INV_SHIFT           23
#define SGX544_PDS_BRA_INV_FLAG            BIT(SGX544_PDS_BRA_INV_SHIFT)
#define SGX544_PDS_BRA_TARGET_MASK         GENMASK(22, 0)
#define SGX544_PDS_BRA_CC_VAL_PE_A         3u  /* the pixel event's first test */
#define SGX544_PDS_BRA_CC_VAL_PE_B         4u  /* its second */
#define SGX544_PDS_RAW_HALT                0xaf000000u

/* PDS data in 2-dword rows: row r is DS0 words 4r, 4r+1, DS1 4r+2, 4r+3. */
#define SGX544_PDS_ROW_WORDS               4u

/* DOUTU word 0: temporaries in fours, the code base, the offset in its
 * window (in bytes, its low three bits clear, on this core). */
#define SGX544_DOUTU_W0_TEMPS_MASK         GENMASK(31, 24)
#define SGX544_DOUTU_W0_OFFSET_MASK        GENMASK(22, 4)
#define SGX544_DOUTU_W0_BASE_MASK          GENMASK(3, 0)
#define SGX544_DOUTU_TEMPS_PER_UNIT        4u
#define SGX544_DOUTU_OFFSET_ALIGN_BYTES    8u
/* DOUTU word 1 of an untextured pixel task (the secondary's and the
 * clear's). */
#define SGX544_DOUTU_W1_RAW_PIXEL          0x00000004u

/* ---- the pixel-event program -------------------------------------------- */

/*
 * 12 data words (3 rows) then 13 code words: words 0 and 4 the end-of-tile
 * task's DOUTU word 0, word 2 the end-of-render task's, words 6-11 the in0
 * path's constants (the blit's copy_words[]).
 */
#define SGX544_PE_DATA_WORDS               12u
#define SGX544_PE_CODE_WORDS               13u
#define SGX544_PE_WORDS                    (SGX544_PE_DATA_WORDS + SGX544_PE_CODE_WORDS)
#define SGX544_PE_ROWS                     3u
#define SGX544_PE_EOT_WORD                 0u
#define SGX544_PE_EOR_WORD                 2u
#define SGX544_PE_EOT_AGAIN_WORD           4u
#define SGX544_PE_W6_WORD                  6u
#define SGX544_PE_W6_RAW                   0x00020000u /* not read by the code traced */
#define SGX544_PE_IN0_MASK_WORD            7u
#define SGX544_PE_IN0_RAW_MASK             0xfffeffffu /* in0 with b16 clear */
#define SGX544_PE_IN1_TEST_WORD            8u
#define SGX544_PE_IN1_RAW_TEST             0x00000100u /* in1's b8, tested */
#define SGX544_PE_W9_WORD                  9u
#define SGX544_PE_W9_RAW                   0x00030000u /* not read by the code traced */
#define SGX544_PE_IN0_OR_WORD              10u
#define SGX544_PE_IN0_RAW_OR               0x00020000u /* ORed into in0's word */

/* ---- the end-of-tile task ----------------------------------------------- */

/*
 * fa440700, then limm r0-r5 [skipinv], then the emit to the PBE that ends
 * the task. r0 the control word, r1 the destination, r2 0x1f, r3 0, r4 0,
 * r5 the extents.
 */
#define SGX544_EOT_REGS                    6u
#define SGX544_EOT_TEMPS                   SGX544_EOT_REGS
/* r0: b20-23 the channel order the emit writes; 3 writes the colour as it
 * is (sgx544-a31.md). The render form's other bits are 0x00010000. */
#define SGX544_EOT_R0_CHAN_MASK            GENMASK(23, 20)
#define SGX544_EOT_R0_CHAN_VAL_RGBA        3u
#define SGX544_EOT_R0_RAW_RENDER_LAYOUT    0x00010000u /* not understood */
#define SGX544_EOT_R2_RAW_RENDER           0x0000001fu /* not understood */
#define SGX544_EOT_R5_WIDTH_MASK           GENMASK(11, 0)  /* width - 1 */
#define SGX544_EOT_R5_HEIGHT_MASK          GENMASK(23, 12) /* height - 1 */
/*
 * The emit: the event task's emit (00c00082 fb20b108) with l21-25 = 25,
 * l16-20 clear, and its high word's low half 0x0002.
 */
#define SGX544_EMIT_LO_RAW_EVENT           0x00c00082u
#define SGX544_EMIT_HI_RAW_EVENT           0xfb20b108u
#define SGX544_EMIT_LO_L_MASK              GENMASK(25, 21)
#define SGX544_EMIT_LO_L_VAL_PBE           25u
#define SGX544_EMIT_LO_RPT_MASK            GENMASK(20, 16)
#define SGX544_EMIT_HI_KEEP_MASK           GENMASK(31, 16)
#define SGX544_EMIT_HI_LOW_MASK            GENMASK(15, 0)
#define SGX544_EMIT_HI_LOW_VAL_PBE         0x0002u

/*
 * The end-of-render task (the pixel event's second path): limm r0 and r1
 * to 0, then this emit. Not understood; the copy that completes runs it.
 */
#define SGX544_EOR_REGS                    2u
#define SGX544_EOR_EMIT_LO_RAW             0x81200000u
#define SGX544_EOR_EMIT_HI_RAW             0xfb260000u

#endif
