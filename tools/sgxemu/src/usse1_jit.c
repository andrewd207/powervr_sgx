// SPDX-License-Identifier: MIT
/* Copyright © 2026 Andrew Haines */

/*
 * The USSE1 side of the code cache (usse1_jit.h). usse2_jit.c keeps each code page's
 * words; here a word's kept decode is made, and run. A word the cache has no handler of its
 * own for runs as usse1.c's exec() of its kept form, so the work skipped is the fetch and
 * form_of()'s match against every pattern. The rest (mov, the bitwise class, limm,
 * the branches, nop, idf, wdf and phas.i) run here from the fields usse1.c read once
 * (sgxemu_usse1_jit_describe()), through usse1_opnd.c's own operand reads and writes; each does
 * exactly what exec() does with it, its counters and the task's history included, and is
 * only chosen where that run can't stop the task.
 */
#include <string.h>

#include "usse1_jit.h"

/* the task's last words (usse1.c's exec()): a ring of this many */
#define USSE1_JIT_HIST		(sizeof(((struct sgxemu_task *)0)->hist_pc) / sizeof(uint32_t))
#define USSE1_JIT_SHIFT_MAX	32
#define USSE1_JIT_SIGN_SHIFT	31

bool usse1_jit_decode(const struct sgxemu *e, uint64_t w, struct usse1_jit_word *d)
{
	memset(d, 0, sizeof(*d));
	d->w = w;
	return sgxemu_usse1_jit_describe(e, w, &d->f);
}

bool usse1_jit_run_base(struct sgxemu *e, struct sgxemu_task *t, const struct usse1_jit_word *d)
{
	return sgxemu_usse1_exec_form(e, t, d->w, d->f.form);
}

/* what exec() keeps for every word before it runs it */
static inline void own_count(struct sgxemu *e, struct sgxemu_task *t, const struct usse1_jit_word *d)
{
	e->stats.insns++;
	t->hist_pc[t->hist_n % USSE1_JIT_HIST] = t->pc;
	t->hist_w[t->hist_n++ % USSE1_JIT_HIST] = d->w;
	sgxemu_time_word(t, d->f.tflags);
}

/* pred3 (usse1_pred3()); pn is never described */
static bool pred_holds(const struct sgxemu_task *t, unsigned int p)
{
	switch (p) {
	case 0:
		return true;
	case 1: case 2: case 3: case 4:
		return t->p[p - 1];
	case 5:
		return !t->p[0];
	case 6:
		return !t->p[1];
	}
	return false;
}

static uint32_t rotl32(uint32_t v, unsigned int n)
{
	n %= USSE1_JIT_SHIFT_MAX;
	return n ? (v << n) | (v >> (USSE1_JIT_SHIFT_MAX - n)) : v;
}

/* usse1.c's bitwise_op() */
static uint32_t bitwise_op(unsigned int op, uint32_t a, uint32_t b)
{
	switch (op) {
	case SGXEMU_USSE_BW_AND: return a & b;
	case SGXEMU_USSE_BW_OR: return a | b;
	case SGXEMU_USSE_BW_XOR: return a ^ b;
	case SGXEMU_USSE_BW_SHL: return b >= USSE1_JIT_SHIFT_MAX ? 0 : a << b;
	case SGXEMU_USSE_BW_SHR: return b >= USSE1_JIT_SHIFT_MAX ? 0 : a >> b;
	case SGXEMU_USSE_BW_ROL: return rotl32(a, b);
	}
	return (uint32_t)((int32_t)a >> (b > USSE1_JIT_SIGN_SHIFT ? USSE1_JIT_SIGN_SHIFT : b));
}

static void own_mov(struct sgxemu *e, struct sgxemu_task *t, const struct sgxemu_usse1_jit_form *f)
{
	uint32_t iters = f->iters, v;

	for (unsigned int k = 0; iters; k++, iters >>= 1) {
		if (!(iters & 1))
			continue;
		usse1_read(e, t, &f->s1, USSE1_SLOT_SRC1, k, &v);
		usse1_write(e, t, &f->d, USSE1_SLOT_DST, k, v);
	}
}

static void own_bitwise(struct sgxemu *e, struct sgxemu_task *t, const struct sgxemu_usse1_jit_form *f)
{
	uint32_t iters = f->iters, a, b;

	for (unsigned int k = 0; iters; k++, iters >>= 1) {
		if (!(iters & 1))
			continue;
		usse1_read(e, t, &f->s1, USSE1_SLOT_SRC1, k, &a);
		if (f->s2_imm)
			b = f->imm;
		else
			usse1_read(e, t, &f->s2, USSE1_SLOT_SRC2, k, &b);
		if (f->inv)
			b = ~b;
		usse1_write(e, t, &f->d, USSE1_SLOT_DST, k, bitwise_op(f->op, a, b));
	}
}

bool usse1_jit_run_own(struct sgxemu *e, struct sgxemu_task *t, const struct usse1_jit_word *d)
{
	const struct sgxemu_usse1_jit_form *f = &d->f;
	uint32_t next = t->pc + USSE1_INSN_BYTES;

	own_count(e, t, d);
	if (!pred_holds(t, f->pred)) {
		/* skipped, [end] or not */
		t->pc = next;
		return true;
	}
	switch (f->kind) {
	case SGXEMU_USSE1_JIT_MOV:
		own_mov(e, t, f);
		break;
	case SGXEMU_USSE1_JIT_BITWISE:
		own_bitwise(e, t, f);
		break;
	case SGXEMU_USSE1_JIT_LIMM:
		usse1_write(e, t, &f->d, USSE1_SLOT_DST, 0, f->imm);
		break;
	case SGXEMU_USSE1_JIT_BA:
		if (f->link)
			t->link = next;
		next = t->code_base + (uint32_t)f->target * USSE1_INSN_BYTES;
		break;
	case SGXEMU_USSE1_JIT_BR:
		if (f->link)
			t->link = next;
		next = t->pc + (uint32_t)f->target * USSE1_INSN_BYTES;
		break;
	case SGXEMU_USSE1_JIT_LAPC:
		next = t->link;
		break;
	case SGXEMU_USSE1_JIT_PHASI:
		if (f->fa44)
			t->ran_fa44 = true;
		if (!f->end) {
			t->phase1 = t->code_base + (uint32_t)f->target * USSE1_INSN_BYTES;
			t->has_phase1 = true;
		}
		break;
	default:	/* nop, idf, wdf */
		break;
	}
	if (f->end)
		return false;
	t->pc = next;
	return true;
}
