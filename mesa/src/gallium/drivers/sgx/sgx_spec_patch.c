/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/* A USSE2 program's uniform immediates patched in place (sgx_spec_patch.h) */

#include <stdlib.h>
#include <string.h>

#include "sgx2_isa.h"
#include "sgx_spec_patch.h"

/* an f32's sign bit, exponent and mantissa fields */
#define SPEC_F32_SIGN_SHIFT     31u
#define SPEC_F32_SIGN_FLAG      BIT(SPEC_F32_SIGN_SHIFT)
#define SPEC_F32_EXP_SHIFT      23u
#define SPEC_F32_EXP_MASK       GENMASK(30, SPEC_F32_EXP_SHIFT)
#define SPEC_F32_MANTISSA_MASK  GENMASK(SPEC_F32_EXP_SHIFT - 1, 0)
#define SPEC_F32_MAGNITUDE_MASK GENMASK(30, 0)
#define SPEC_F32_EXP_BIAS       127u
/* exponent 0 is zero or denormal, 0xff infinity or NaN */
#define SPEC_F32_EXP_ZERO       0u
#define SPEC_F32_EXP_INF_NAN    0xffu

/*
 * f32 values the compiler or its NIR lowering treats specially: the
 * constants in sgx2_compile.c (S2_F32_ZERO_BITS, S2_F32_ONE_BITS,
 * S2_F32_HALF_BITS, S2_F32_2M16_BITS, S2_F32_2P16_BITS, S2_F32_NEG_2P16_BITS,
 * S2_F32_2P23_BITS, S2_F32_NEG_ZERO_BITS, S2_POINT_SIZE_MAX_BITS), the small
 * immediates sgx_nir.c inserts (0.75, 1.0, -1.0, 2.0, -2.0, 4.0) and a few
 * common ones (0.25, pi).  A uniform value equal to one of these can take a
 * different path: 1.0 folds a multiply away (s2_src_is_one), gl_PointSize is
 * clamped at 511.0 (s2_vertex_output), and a constant equal to another
 * constant can be broadcast or reused (s2_copy_lanes, s2_copy_find).
 */
#define SPEC_F32_ZERO_BITS            0x00000000u /* +0.0 */
#define SPEC_F32_NEG_ZERO_BITS        0x80000000u /* -0.0 */
#define SPEC_F32_ONE_BITS             0x3f800000u /* 1.0 */
#define SPEC_F32_NEG_ONE_BITS         0xbf800000u /* -1.0 */
#define SPEC_F32_HALF_BITS            0x3f000000u /* 0.5 */
#define SPEC_F32_NEG_HALF_BITS        0xbf000000u /* -0.5 */
#define SPEC_F32_TWO_BITS             0x40000000u /* 2.0 */
#define SPEC_F32_NEG_TWO_BITS         0xc0000000u /* -2.0 */
#define SPEC_F32_QUARTER_BITS         0x3e800000u /* 0.25 */
#define SPEC_F32_NEG_QUARTER_BITS     0xbe800000u /* -0.25 */
#define SPEC_F32_THREE_QUARTERS_BITS  0x3f400000u /* 0.75 */
#define SPEC_F32_NEG_THREE_QUARTERS_BITS 0xbf400000u /* -0.75 */
#define SPEC_F32_FOUR_BITS            0x40800000u /* 4.0 */
#define SPEC_F32_NEG_FOUR_BITS        0xc0800000u /* -4.0 */
#define SPEC_F32_2M16_BITS            0x37800000u /* 2^-16 */
#define SPEC_F32_NEG_2M16_BITS        0xb7800000u /* -2^-16 */
#define SPEC_F32_2P16_BITS            0x47800000u /* 2^16 */
#define SPEC_F32_NEG_2P16_BITS        0xc7800000u /* -2^16 */
#define SPEC_F32_2P23_BITS            0x4b000000u /* 2^23 */
#define SPEC_F32_NEG_2P23_BITS        0xcb000000u /* -2^23 */
#define SPEC_F32_PI_BITS              0x40490fdbu /* pi */
#define SPEC_F32_NEG_PI_BITS          0xc0490fdbu /* -pi */
#define SPEC_F32_POINT_SIZE_MAX_BITS  0x43ff8000u /* 511.0: gl_PointSize's clamp */

static const uint32_t spec_special_bits[] = {
   SPEC_F32_ZERO_BITS,
   SPEC_F32_NEG_ZERO_BITS,
   SPEC_F32_ONE_BITS,
   SPEC_F32_NEG_ONE_BITS,
   SPEC_F32_HALF_BITS,
   SPEC_F32_NEG_HALF_BITS,
   SPEC_F32_TWO_BITS,
   SPEC_F32_NEG_TWO_BITS,
   SPEC_F32_QUARTER_BITS,
   SPEC_F32_NEG_QUARTER_BITS,
   SPEC_F32_THREE_QUARTERS_BITS,
   SPEC_F32_NEG_THREE_QUARTERS_BITS,
   SPEC_F32_FOUR_BITS,
   SPEC_F32_NEG_FOUR_BITS,
   SPEC_F32_2M16_BITS,
   SPEC_F32_NEG_2M16_BITS,
   SPEC_F32_2P16_BITS,
   SPEC_F32_NEG_2P16_BITS,
   SPEC_F32_2P23_BITS,
   SPEC_F32_NEG_2P23_BITS,
   SPEC_F32_PI_BITS,
   SPEC_F32_NEG_PI_BITS,
   SPEC_F32_POINT_SIZE_MAX_BITS,
};

/* a value the compiler may treat differently from an ordinary normal float */
static bool
spec_bits_special(uint32_t bits)
{
   uint32_t exp = (bits & SPEC_F32_EXP_MASK) >> SPEC_F32_EXP_SHIFT;

   /* zero, denormal, infinity and NaN */
   if (exp == SPEC_F32_EXP_ZERO || exp == SPEC_F32_EXP_INF_NAN)
      return true;
   /* gl_PointSize is clamped above 511.0 (s2_vertex_output) */
   if ((bits & SPEC_F32_MAGNITUDE_MASK) > SPEC_F32_POINT_SIZE_MAX_BITS)
      return true;
   for (unsigned i = 0; i < sizeof(spec_special_bits) / sizeof(spec_special_bits[0]); i++)
      if (bits == spec_special_bits[i])
         return true;
   return false;
}

/* the xorshift32 generator's shifts and its seeds, one a random probe */
#define SPEC_XORSHIFT_A         13u
#define SPEC_XORSHIFT_B         17u
#define SPEC_XORSHIFT_C         5u
#define SPEC_PROBE_SEED_A       0x9e3779b9u
#define SPEC_PROBE_SEED_B       0x85ebca6bu

/*
 * random probe values: A's are negative and small (2^-20 to 2^-11), B's
 * positive and large (256.0 to 511.0).  Every fold (as is, negated,
 * absolute, negated absolute) has a different sign pair between the probes,
 * and the two magnitudes tell components apart; both sets avoid the values
 * the compiler treats specially, including the 511.0 gl_PointSize clamp.
 */
#define SPEC_PROBE_A_EXP_HALF   20u
#define SPEC_PROBE_A_EXP_SPAN   10u
#define SPEC_PROBE_B_EXP_ADD    8u
#define SPEC_PROBE_B_EXP_BIAS   (SPEC_F32_EXP_BIAS + SPEC_PROBE_B_EXP_ADD)

static uint32_t
xorshift32(uint32_t *s)
{
   uint32_t x = *s;

   x ^= x << SPEC_XORSHIFT_A;
   x ^= x >> SPEC_XORSHIFT_B;
   x ^= x << SPEC_XORSHIFT_C;
   return *s = x;
}

void
sgx_spec_probe_values(unsigned p, uint32_t *values, unsigned n)
{
   uint32_t s = p == SGX_SPEC_PROBE_RANDOM_A ? SPEC_PROBE_SEED_A : SPEC_PROBE_SEED_B;

   for (unsigned k = 0; k < n; k++) {
      uint32_t v;
      bool bad;

      do {
         uint32_t r = xorshift32(&s);
         uint32_t e = p == SGX_SPEC_PROBE_RANDOM_A
                         ? SPEC_F32_EXP_BIAS - SPEC_PROBE_A_EXP_HALF +
                              r % SPEC_PROBE_A_EXP_SPAN
                         : SPEC_PROBE_B_EXP_BIAS;

         v = (xorshift32(&s) & SPEC_F32_MANTISSA_MASK) | e << SPEC_F32_EXP_SHIFT;
         /* A is negative, B positive: the sign pair of every fold differs */
         if (p == SGX_SPEC_PROBE_RANDOM_A)
            v |= SPEC_F32_SIGN_FLAG;
         bad = spec_bits_special(v);
         for (unsigned j = 0; j < k && !bad; j++)
            bad = values[j] == v;
      } while (bad);
      values[k] = v;
   }
}

uint32_t
sgx_spec_fold_bits(enum sgx_spec_fold fold, uint32_t bits)
{
   switch (fold) {
   case SGX_SPEC_FOLD_NEG:
      return bits ^ SPEC_F32_SIGN_FLAG;
   case SGX_SPEC_FOLD_ABS:
      return bits & ~SPEC_F32_SIGN_FLAG;
   case SGX_SPEC_FOLD_NEG_ABS:
      return bits | SPEC_F32_SIGN_FLAG;
   default:
      return bits;
   }
}

/* a limm of imm into r0, through the text assembler (every field but the immediate as it
 * makes them) */
#define SPEC_LIMM_LINE    "limm r0, #0"
#define SPEC_ASM_ERR_BYTES 128u

static uint64_t
limm_word(uint32_t imm)
{
   struct sgx2_isa_instr in;
   char err[SPEC_ASM_ERR_BYTES];

   memset(&in, 0, sizeof(in));
   if (!sgx2_isa_asm_line(SPEC_LIMM_LINE, &in, err, sizeof(err)))
      return 0;
   in.imm = imm;
   return sgx2_isa_encode(&in, SGX2_ISA_CORE_SGX544);
}

uint64_t
sgx_spec_limm_place(uint32_t imm)
{
   return limm_word(imm) ^ limm_word(0);
}

/* values whose immediate bits' scatter place_table checks: every bit, the sign and the
 * lowest bit, 1.0, and a mixed pattern */
#define SPEC_PLACE_CHECK_ALL_BITS 0xffffffffu
#define SPEC_PLACE_CHECK_SIGN_LOW 0x80000001u
#define SPEC_PLACE_CHECK_ONE_BITS SPEC_F32_ONE_BITS
#define SPEC_PLACE_CHECK_MIXED    0x12345678u

/* the scatter of each immediate bit, and whether it is a scatter at all
 * (every value's place the XOR of its bits' places) */
static bool
place_table(uint64_t table[SGX_SPEC_IMM_BITS])
{
   static const uint32_t checks[] = {SPEC_PLACE_CHECK_ALL_BITS, SPEC_PLACE_CHECK_SIGN_LOW,
                                     SPEC_PLACE_CHECK_ONE_BITS, SPEC_PLACE_CHECK_MIXED};

   for (unsigned b = 0; b < SGX_SPEC_IMM_BITS; b++)
      table[b] = sgx_spec_limm_place(BIT(b));
   for (unsigned i = 0; i < sizeof(checks) / sizeof(checks[0]); i++) {
      uint64_t x = 0;

      for (unsigned b = 0; b < SGX_SPEC_IMM_BITS; b++)
         if (checks[i] >> b & 1)
            x ^= table[b];
      if (x != sgx_spec_limm_place(checks[i]))
         return false;
   }
   return true;
}

static uint64_t
place_of(const uint64_t table[SGX_SPEC_IMM_BITS], uint32_t v)
{
   uint64_t x = 0;

   for (unsigned b = 0; v; b++, v >>= 1)
      if (v & 1)
         x ^= table[b];
   return x;
}

bool
sgx_spec_patch_compatible(const struct sgx_spec_patch *t, const uint32_t *values,
                          unsigned n_values)
{
   if (!t->ok || n_values < t->n_values || (n_values && !values))
      return false;
   for (unsigned k = 0; k < n_values; k++) {
      if (spec_bits_special(values[k]))
         return false;
      for (unsigned j = 0; j < k; j++)
         if (values[j] == values[k])
            return false;
   }
   return true;
}

bool
sgx_spec_patch_build(const struct sgx_spec_probe *probes, struct sgx_spec_patch *t,
                     const char **why)
{
   const struct sgx_spec_probe *a = &probes[SGX_SPEC_PROBE_RANDOM_A];
   const uint64_t *table = t->place;
   unsigned n = a->n_code, max_k = 0;

   memset(t, 0, sizeof(*t));
   *why = NULL;
   if (!place_table(t->place)) {
      *why = "a limm's immediate is not a fixed scatter of its bits";
      return false;
   }
   for (unsigned p = 0; p < SGX_SPEC_PROBES; p++) {
      if (!probes[p].code || probes[p].n_code != n || probes[p].shape != a->shape ||
          probes[p].n_values != a->n_values) {
         *why = "the probe values gave programs of different shapes";
         return false;
      }
   }
   t->code = malloc(n * sizeof(*t->code));
   t->relocs = malloc(n * sizeof(*t->relocs));
   if (!t->code || !t->relocs) {
      sgx_spec_patch_free(t);
      *why = "no memory";
      return false;
   }
   t->n_code = n;
   /* the immediate's bits in a word: a candidate's word with its value taken out must have
    * none left (the sign fold is a constant, which XOR alone would fold into the word) */
   uint64_t imm_bits = 0;

   for (unsigned b = 0; b < SGX_SPEC_IMM_BITS; b++)
      imm_bits |= table[b];
   for (unsigned i = 0; i < n; i++) {
      bool same = true;

      for (unsigned p = 1; p < SGX_SPEC_PROBES; p++)
         same &= probes[p].code[i] == a->code[i];
      t->code[i] = a->code[i];
      if (same)
         continue;
      /* the one component and fold that explain this word in every probe */
      unsigned found = 0;
      struct sgx_spec_reloc r = {0};
      uint64_t base = 0;

      for (unsigned k = 0; k < a->n_values; k++) {
         for (unsigned f = 0; f < SGX_SPEC_FOLDS; f++) {
            uint64_t b = a->code[i] ^ place_of(table, sgx_spec_fold_bits(f, a->values[k]));
            bool all = !(b & imm_bits);

            for (unsigned p = 1; p < SGX_SPEC_PROBES && all; p++)
               all = probes[p].code[i] ==
                     (b ^ place_of(table, sgx_spec_fold_bits(f, probes[p].values[k])));
            if (all) {
               found++;
               r = (struct sgx_spec_reloc){.word = i, .k = (uint16_t)k, .fold = (uint8_t)f};
               base = b;
            }
         }
      }
      if (found != 1) {
         *why = found ? "a word more than one uniform component explains"
                      : "a word that changes with the values other than as one uniform's limm";
         sgx_spec_patch_free(t);
         return false;
      }
      t->code[i] = base;
      t->relocs[t->n_relocs++] = r;
      max_k = r.k + 1u > max_k ? r.k + 1u : max_k;
   }
   t->n_values = max_k;
   t->ok = true;
   return true;
}

void
sgx_spec_patch_apply(const struct sgx_spec_patch *t, const uint32_t *values, uint64_t *out)
{
   memcpy(out, t->code, t->n_code * sizeof(*out));
   for (unsigned j = 0; j < t->n_relocs; j++) {
      const struct sgx_spec_reloc *r = &t->relocs[j];

      out[r->word] |= place_of(t->place, sgx_spec_fold_bits(r->fold, values[r->k]));
   }
}

void
sgx_spec_patch_free(struct sgx_spec_patch *t)
{
   free(t->code);
   free(t->relocs);
   memset(t, 0, sizeof(*t));
}
