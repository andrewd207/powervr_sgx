/* SPDX-License-Identifier: MIT */
/* Copyright © 2026 Andrew Haines */

/*
 * The USSE1 side of the code cache (usse1_jit.c). The cache itself, its pages, epochs,
 * translations, quads and the x86-64 back end, is usse2_jit.c's, shared by both ISAs and
 * switched by the same SGXEMU_JIT, SGXEMU_JIT_CHECK and SGXEMU_JIT_STATS (usse2_jit.h).
 * For a USSE1 profile each kept word holds a struct usse1_jit_word: the word, its form
 * decoded once by usse1.c, and the fields of the forms the cache runs itself.
 * The interpreter (usse1.c, usse1_opnd.c, usse1_float.c, usse1_smp.c) stays the reference.
 */
#ifndef SGXEMU_USSE1_JIT_H
#define SGXEMU_USSE1_JIT_H

#include <stdbool.h>
#include <stdint.h>

#include "usse1.h"

struct usse1_jit_word {
	uint64_t w;
	struct sgxemu_usse1_jit_form f;		/* usse1.c's decode of it */
};

/* @d made for word @w: true if the cache has a handler of its own for it */
bool usse1_jit_decode(const struct sgxemu *e, uint64_t w, struct usse1_jit_word *d);
/* the interpreter's run of the word, from its kept form */
bool usse1_jit_run_base(struct sgxemu *e, struct sgxemu_task *t, const struct usse1_jit_word *d);
/* the cache's own handler for it: what the interpreter's run does, nothing else */
bool usse1_jit_run_own(struct sgxemu *e, struct sgxemu_task *t, const struct usse1_jit_word *d);

#endif /* SGXEMU_USSE1_JIT_H */
