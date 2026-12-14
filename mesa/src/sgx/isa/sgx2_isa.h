/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * USSE2 (SGX544) instructions of the classes sgx2.xml describes: the
 * encoder and disassembler generated from it, and a text assembler. The
 * text notation is sgx.xml's (README.md), with the differences sgx2.xml's
 * header lists.
 *
 * Operands are given by slot: dst, src[0] (src0, or ld/st's base), src[1]
 * (src1), src[2] (src2). Fields a form doesn't have are ignored.
 */

#ifndef SGX2_ISA_H
#define SGX2_ISA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "sgx2-isa-enums.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bit helpers (docs/NAMING.md), where the platform has none. */
#ifndef BIT
#define BIT(n) (1u << (n))
#endif
#ifndef GENMASK
#define GENMASK(h, l) ((~0u >> (31 - (h))) & (~0u << (l)))
#endif
#ifndef GENMASK_ULL
#define GENMASK_ULL(h, l) ((~0ull >> (63 - (h))) & (~0ull << (l)))
#endif
#ifndef FIELD_PREP
#define FIELD_PREP(m, v) (((v) << __builtin_ctzll(m)) & (m))
#endif
#ifndef FIELD_GET
#define FIELD_GET(m, v) (((v) & (m)) >> __builtin_ctzll(m))
#endif

/* The class, h27-31 of an instruction (bits 59-63, low word first). */
#define SGX2_ISA_CLASS_MASK      GENMASK_ULL(63, 59)
#define SGX2_ISA_CLASS_VAL_FMA   0x00
#define SGX2_ISA_CLASSES         32

/*
 * Register-pair operands (the float classes): a number field names pair
 * n, the registers 2n and 2n+1, and struct sgx2_isa_src's num is the
 * pair's first register. The operand hierarchies of sgx2.xml take
 * NUM | BANK << 6 (#pdst, #psrc) or NUM | BANK << 6 with a 1-bit bank
 * (#psrc0).
 */
#define SGX2_ISA_REGS_PER_PAIR       2
#define SGX2_ISA_PDST_NUM_MASK       GENMASK(5, 0)
#define SGX2_ISA_PDST_BANK_MASK      GENMASK(7, 6)
#define SGX2_ISA_PSRC_NUM_MASK       GENMASK(5, 0)
#define SGX2_ISA_PSRC_BANK_MASK      GENMASK(7, 6)
#define SGX2_ISA_PSRC0_NUM_MASK      GENMASK(5, 0)
#define SGX2_ISA_PSRC0_BANK_MASK     GENMASK(6, 6)

/* A pair destination's write mask (struct sgx2_isa_instr's wmask). */
#define SGX2_ISA_WMASK_LANE0_SHIFT   0
#define SGX2_ISA_WMASK_LANE0_FLAG    BIT(SGX2_ISA_WMASK_LANE0_SHIFT)
#define SGX2_ISA_WMASK_LANE1_SHIFT   1
#define SGX2_ISA_WMASK_LANE1_FLAG    BIT(SGX2_ISA_WMASK_LANE1_SHIFT)
#define SGX2_ISA_WMASK_VAL_NONE      0
#define SGX2_ISA_WMASK_VAL_XY        3

enum sgx2_isa_file {
   SGX2_ISA_FILE_NONE = 0,
   SGX2_ISA_FILE_R,   /* temporaries */
   SGX2_ISA_FILE_O,   /* outputs */
   SGX2_ISA_FILE_PA,  /* primary attributes */
   SGX2_ISA_FILE_SA,  /* secondary attributes */
   SGX2_ISA_FILE_IX,  /* ixbank[idx<ixreg> + num] */
   SGX2_ISA_FILE_C,   /* hardware constants c0-c63 */
   SGX2_ISA_FILE_G,   /* special registers */
   SGX2_ISA_FILE_IMM, /* #num */
   SGX2_ISA_FILE_I,   /* internal registers */
   SGX2_ISA_FILE_IDX, /* index registers (destination only) */
   SGX2_ISA_FILE_B3,  /* a pair operand's bank code 3, meaning unknown: b3_<n> */
};

/*
 * What a pair operand's lanes do. A source: a vector (both lanes, no
 * suffix), a broadcast of the pair's first (.x) or second (.y) register,
 * or .vy, a vector with its lane-select bit set. A destination: both
 * lanes, or .x / .y / ._ (struct sgx2_isa_instr's wmask holds the mask).
 */
enum sgx2_isa_lane {
   SGX2_ISA_LANE_XY = 0,
   SGX2_ISA_LANE_X,
   SGX2_ISA_LANE_Y,
   SGX2_ISA_LANE_VY,
   SGX2_ISA_LANE_NONE, /* destination only: ._ */
};

/*
 * Bits with no known meaning, per class: each is a field printed as
 * "<bits>=n" (h9_11=n) when it differs from its usual value, the value
 * every word usse2-isa.md quotes for the class has.
 */
enum sgx2_isa_unnamed {
   SGX2_ISA_UNNAMED_C00_L19_20,
   SGX2_ISA_UNNAMED_C00_H9_11,
   SGX2_ISA_UNNAMED_C00_H14,
   SGX2_ISA_UNNAMED_C00_H16_17,
   SGX2_ISA_UNNAMED_C00_H19_20,
   SGX2_ISA_UNNAMED_C00_H22,
   SGX2_ISA_UNNAMED_C00_H23,
   SGX2_ISA_UNNAMED_C00_H24_26,
   SGX2_ISA_UNNAMED_COUNT,
};

#define SGX2_ISA_C00_L19_20_VAL_USUAL  0
#define SGX2_ISA_C00_H9_11_VAL_USUAL   0
#define SGX2_ISA_C00_H14_VAL_USUAL     0
#define SGX2_ISA_C00_H16_17_VAL_USUAL  0
#define SGX2_ISA_C00_H19_20_VAL_USUAL  0
#define SGX2_ISA_C00_H22_VAL_USUAL     0
#define SGX2_ISA_C00_H23_VAL_USUAL     1
#define SGX2_ISA_C00_H24_26_VAL_USUAL  0

struct sgx2_isa_unnamed_field {
   const char *field; /* sgx2.xml's field: C<class>_<bits> */
   const char *text;  /* the text's name: the bits, h9_11 */
   uint8_t usual;
};

extern const struct sgx2_isa_unnamed_field
   sgx2_isa_unnamed_fields[SGX2_ISA_UNNAMED_COUNT];

/* The class an unnamed field belongs to, and the largest value it holds. */
unsigned sgx2_isa_unnamed_class(enum sgx2_isa_unnamed u);
unsigned sgx2_isa_unnamed_max(enum sgx2_isa_unnamed u);

/* The class of a float form's words; SGX2_ISA_CLASSES for the others. */
unsigned sgx2_isa_opc_class(enum sgx2_isa_opc opc);

enum sgx2_isa_fmt {
   SGX2_ISA_FMT_NONE = 0,
   SGX2_ISA_FMT_F16,
   SGX2_ISA_FMT_C10,
};

struct sgx2_isa_src {
   uint8_t file;   /* enum sgx2_isa_file */
   uint8_t fmt;    /* enum sgx2_isa_fmt: number bit 6 under test's fmt */
   uint8_t half;   /* F16 half (0 lo, 1 hi) */
   uint8_t ixbank; /* IX: 0 r, 1 o, 2 pa, 3 sa */
   uint8_t ixreg;  /* IX: 1 or 2 */
   bool neg;       /* ima16 / ima32 src2; fma srca (the product) and addend */
   bool abs;       /* fma */
   uint8_t lane;   /* enum sgx2_isa_lane: pair operands */
   uint32_t num;   /* register, constant, immediate, or IX offset */
};

struct sgx2_isa_instr {
   enum sgx2_isa_opc opc;

   /* Common */
   uint8_t pred; /* the class's predicate field (enum sgx2_isa_pred3/pred2) */
   bool skipinv, nosched, syncs, fmt, moe;
   bool end_guess; /* h18: the end-of-program candidate, unconfirmed */
   uint8_t rpt;    /* repeat count; 0 and 1 both mean once */
   uint8_t drc;

   struct sgx2_isa_src dst, src[3];

   /* test / testmask */
   uint8_t alu;   /* enum sgx2_isa_test_alu */
   uint8_t tcond; /* enum sgx2_isa_test_cond */
   uint8_t pdst, chan, ttype;
   uint8_t h12_15;   /* meaning unknown on USSE2 */
   bool has_nodst;   /* without a destination, the dst field holds nodst */
   uint16_t nodst;   /* (default 0x280 when has_nodst is false) */
   bool f2_0;

   /* bitwise */
   bool inv, partial;
   uint8_t rot;

   /* ld / st */
   uint8_t am, size;
   bool range, preinc, postinc, f2_2, f2_3, f2_9, f3_13;

   /* special */
   int32_t target;
   bool link, f1_22, syncend, xsyncend, f2_26, f3_5;
   int16_t v[4];   /* smlsi values */
   bool swzf[4];   /* smlsi: the value is a swizzle */
   uint8_t lim[3]; /* smlsi */
   uint32_t imm;   /* limm */
   bool h7;        /* emit: h7, no difference seen on the hardware */

   /* ima16 / imae / ima32 */
   bool sat, sgn, dflag1, s0hi, s1hi, s2hi, cout, cin, negp;
   uint8_t f2_15, f1, f2, t2, hi, cin3, ci;

   /* float classes */
   uint8_t wmask; /* SGX2_ISA_WMASK_LANE0_FLAG | ..._LANE1_FLAG */
   bool h13;      /* fma: moves a product source's lane 1 */
   /* the unnamed fields, each as its value XOR its usual value, so a
    * zeroed struct holds the usual word */
   uint8_t unnamed[SGX2_ISA_UNNAMED_COUNT];

   /* unknown: the raw words, low word in bits 0-31 */
   uint64_t raw;
};

/* Cores sgx2.xml describes; the value is the core's number. */
enum sgx2_isa_core {
   SGX2_ISA_CORE_SGX544 = 544,
};

/* Whether sgx2.xml describes the core (0 counts as SGX544). */
bool sgx2_isa_core_supported(unsigned core);

/* What sgx2.xml's expressions read as ISA_GPU_ID(): core * 100. */
uint32_t sgx2_isa_gpu_id(unsigned core);

/* The unknown.c<nn> form for a class sgx2.xml doesn't describe, else 0. */
enum sgx2_isa_opc sgx2_isa_unknown_opc(unsigned cls);

/* Encode one instruction for a core (0: SGX544). */
uint64_t sgx2_isa_encode(const struct sgx2_isa_instr *instr, unsigned core);

/* Disassemble n instructions (low word first) to out, one per line. */
void sgx2_disasm(const uint32_t *words, unsigned n, FILE *out, unsigned core);

/*
 * One instruction to a string (no newline); false if no form matched (the
 * string then holds the decoder's message).
 */
bool sgx2_disasm_one(uint64_t word, unsigned core, char *buf, size_t size);

/*
 * Parse one line of the text notation into *instr. Returns false with a
 * message in err on a parse error, for a flag the form has no field for, or
 * for a number its field can't hold. A ';' starts a comment.
 */
bool sgx2_isa_asm_line(const char *line, struct sgx2_isa_instr *instr,
                       char *err, size_t errsize);

#ifdef __cplusplus
}
#endif

#endif
