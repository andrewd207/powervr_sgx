/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/* A USSE2 program's uniform immediates patched in place (sgx_spec_patch.h) */

#include <stdlib.h>
#include <string.h>

#include "sgx2_isa.h"
#include "sgx_spec_patch.h"

/* an f32's sign bit, and its exponent and mantissa fields */
#define SPEC_F32_SIGN_SHIFT     31u
#define SPEC_F32_SIGN_FLAG      (1u << SPEC_F32_SIGN_SHIFT)
#define SPEC_F32_EXP_SHIFT      23u
#define SPEC_F32_MANTISSA_MASK  0x007fffffu
#define SPEC_F32_EXP_BIAS       127u
#define SPEC_F32_ONE_BITS       0x3f800000u
/* random probe values: exponents from 2^-SPEC_PROBE_EXP_HALF to 2^(SPEC_PROBE_EXP_HALF - 1),
 * so every value is a normal number, never a NaN, an infinity or a denormal */
#define SPEC_PROBE_EXP_HALF     20u
#define SPEC_PROBE_EXP_SPAN     (2u * SPEC_PROBE_EXP_HALF)
/* the xorshift32 generator's shifts and its seeds, one a random probe */
#define SPEC_XORSHIFT_A         13u
#define SPEC_XORSHIFT_B         17u
#define SPEC_XORSHIFT_C         5u
#define SPEC_PROBE_SEED_A       0x9e3779b9u
#define SPEC_PROBE_SEED_B       0x85ebca6bu

static uint32_t
xorshift32(uint32_t *s)
{
   uint32_t x = *s;

   x ^= x << SPEC_XORSHIFT_A;
   x ^= x >> SPEC_XORSHIFT_B;
   x ^= x << SPEC_XORSHIFT_C;
   return *s = x;
}

/* The random probes' value k: B's has the other sign than A's, so that a fold that keeps or
 * clears the sign is told from one that flips or sets it */
void
sgx_spec_probe_values(unsigned p, uint32_t *values, unsigned n)
{
   uint32_t s = p == SGX_SPEC_PROBE_RANDOM_A ? SPEC_PROBE_SEED_A : SPEC_PROBE_SEED_B;
   uint32_t sa = SPEC_PROBE_SEED_A;

   for (unsigned k = 0; k < n; k++) {
      if (p == SGX_SPEC_PROBE_ZEROS) {
         values[k] = 0;
      } else if (p == SGX_SPEC_PROBE_ONES) {
         values[k] = SPEC_F32_ONE_BITS;
      } else {
         uint32_t r = xorshift32(&s);
         uint32_t e = SPEC_F32_EXP_BIAS - SPEC_PROBE_EXP_HALF + r % SPEC_PROBE_EXP_SPAN;

         values[k] = (xorshift32(&s) & SPEC_F32_MANTISSA_MASK) | e << SPEC_F32_EXP_SHIFT;
         /* A's sign from its own sequence; B's the other one */
         xorshift32(&sa);
         if ((xorshift32(&sa) & SPEC_F32_SIGN_FLAG) != (p == SGX_SPEC_PROBE_RANDOM_A ? 0u : SPEC_F32_SIGN_FLAG))
            values[k] |= SPEC_F32_SIGN_FLAG;
      }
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

/* the scatter of each immediate bit, and whether it is a scatter at all
 * (every value's place the XOR of its bits' places) */
static bool
place_table(uint64_t table[SGX_SPEC_IMM_BITS])
{
   static const uint32_t checks[] = {0xffffffffu, 0x80000001u, 0x3f800000u, 0x12345678u};

   for (unsigned b = 0; b < SGX_SPEC_IMM_BITS; b++)
      table[b] = sgx_spec_limm_place(1u << b);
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
