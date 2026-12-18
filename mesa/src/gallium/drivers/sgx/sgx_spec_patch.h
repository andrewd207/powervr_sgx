/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/*
 * A USSE2 program made again for new uniform values without the compiler
 * (SGX_DEBUG=specpatch).
 *
 * The SGX544's draws have no SA load yet, so the compiler puts each uniform
 * component a program reads into a limm of its value (sgx2_compile.c
 * s2_uniform, uniform_immediates), and sgx_usse2_specialize compiles the
 * program again from its NIR whenever a value changes: about 1.3 million
 * host instructions a program, which kept glmark2's pulsar CPU-bound.
 *
 * The values only reach the program as limm immediates, possibly with a
 * sign modifier folded in (s2_k_bits).  So the program is compiled twice with
 * probe values that are all distinct and avoid every value the compiler
 * treats specially (sgx_spec_patch_compatible has the rule), and the words
 * that differ between the two are the limms of uniform components.  Each such
 * word is matched to the one component k and the one fold (as is, negated,
 * absolute, negated absolute) that explains both probes.  A program whose
 * words differ in any other way between probes (a value that changes the
 * code's shape) gets no template, and keeps being compiled.
 *
 * The compiled shape is only value-independent within the template's equality
 * class: the vector compiler broadcasts equal lanes and reuses copies of equal
 * constants, and folds a multiply by 1.0 (s2_copy_lanes, s2_copy_find,
 * s2_src_is_one), and it clamps gl_PointSize above 511.0 (s2_vertex_output).
 * So new values are patched only when they are in the same class (all
 * distinct and non-special, see sgx_spec_patch_compatible); otherwise the
 * program is compiled normally.  A false "can't patch" only costs a compile.
 */

#ifndef SGX_SPEC_PATCH_H
#define SGX_SPEC_PATCH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* how a uniform component's bits reach the immediate (s2_k_bits's folds) */
enum sgx_spec_fold {
   SGX_SPEC_FOLD_NONE,
   SGX_SPEC_FOLD_NEG,      /* the sign flipped */
   SGX_SPEC_FOLD_ABS,      /* the sign cleared */
   SGX_SPEC_FOLD_NEG_ABS,  /* the sign set */
   SGX_SPEC_FOLDS,
};

/* the probe value sets a template is built from: two all-distinct random sets */
#define SGX_SPEC_PROBE_RANDOM_A 0u
#define SGX_SPEC_PROBE_RANDOM_B 1u
#define SGX_SPEC_PROBES         2u
/* the bits of a limm's immediate */
#define SGX_SPEC_IMM_BITS       32u

/* one patched word: instruction `word` holds component k's bits, folded */
struct sgx_spec_reloc {
   uint32_t word;
   uint16_t k;
   uint8_t fold;
};

/* one probe compile: the values it was given and the words it made */
struct sgx_spec_probe {
   const uint32_t *values;
   unsigned n_values;
   const uint64_t *code;
   unsigned n_code;
   /* a hash of everything else about the program (its registers, outputs,
    * iterations): probes whose shapes differ give no template */
   uint64_t shape;
};

struct sgx_spec_patch {
   bool tried; /* a template was looked for since the program was last compiled */
   bool ok;    /* and found */
   uint64_t *code; /* the program, each patched word's immediate zero */
   unsigned n_code;
   unsigned n_out; /* a vertex program's output registers (the upload's) */
   unsigned n_values; /* the highest component a reloc reads, plus one */
   struct sgx_spec_reloc *relocs;
   unsigned n_relocs;
   /* the probes' program shape (the driver's hash: it patches only a program of that shape) */
   uint64_t shape;
   /* where each immediate bit lies in a limm's word (sgx_spec_limm_place) */
   uint64_t place[SGX_SPEC_IMM_BITS];
};

/* The probe values for probe p (SGX_SPEC_PROBE_*), n of them: all distinct
 * within the set, normal, and not a value the compiler treats specially. */
void sgx_spec_probe_values(unsigned p, uint32_t *values, unsigned n);

/* A template from the probes (SGX_SPEC_PROBES of them, in SGX_SPEC_PROBE_*
 * order): true and *t filled (its arrays malloc'd), or false with the reason
 * in *why. */
bool sgx_spec_patch_build(const struct sgx_spec_probe *probes, struct sgx_spec_patch *t,
                          const char **why);

/* Whether values[0 .. n_values) are in the template's equality class: every
 * value is non-special and no two values that the compiler could merge (a
 * uniform's lanes, or any constants considered for reuse or broadcast) are
 * equal.  n_values is the number of uniform components the program reads. */
bool sgx_spec_patch_compatible(const struct sgx_spec_patch *t, const uint32_t *values,
                               unsigned n_values);

/* The program for values (at least t->n_values of them) into out (t->n_code
 * words). */
void sgx_spec_patch_apply(const struct sgx_spec_patch *t, const uint32_t *values, uint64_t *out);

void sgx_spec_patch_free(struct sgx_spec_patch *t);

/* bits as the fold leaves them */
uint32_t sgx_spec_fold_bits(enum sgx_spec_fold fold, uint32_t bits);
/* where a limm's immediate lies in its word: the word's bits for imm, with
 * every other field zero (the immediate's fields are a fixed scatter, so
 * word ^ place(old) ^ place(new) moves a limm from old to new) */
uint64_t sgx_spec_limm_place(uint32_t imm);

#ifdef __cplusplus
}
#endif

#endif
