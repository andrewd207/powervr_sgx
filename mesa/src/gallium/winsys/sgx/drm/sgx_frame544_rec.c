/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/*
 * The SGX544's frames in the winsys (sgx_frame544.h): what sgx_frame.c's
 * entry points record on this core, and the frame the flush builds from
 * it. A frame is the clear's colour and up to SGX544_TA_DRAWS_MAX
 * triangle-list draws of compiled USSE2 programs. The flush lays the
 * frame's buffers out in the frame rings, runs the builders and puts their
 * words there; the backend's kick sends the job (sgx_powervr_sgx.c).
 *
 * What it doesn't do yet (each logged when met): a frame's background is
 * the clear or, with none, a load of the target's pixels (a masked clear
 * clears every channel); a draw past SGX544_TA_DRAWS_MAX is dropped; twiddled, 4x and non-BGRA8888
 * targets, fragment programs of more than four varying sets, and anything
 * but triangle lists are not drawn; face culling is not applied (both faces
 * are drawn). Depth is tested within the render only: the tile's depth starts
 * at the frame's depth clear (else 1.0) and is never stored or loaded. A
 * vertex program maps its position to window pixels itself
 * (sgx_compile_options viewport): the TA takes it so.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"

#include "sgx_frame.h"

/* the frame rings, as sgx_frame.c names them for sgxws_frame_alloc */
#define ALIGN_PDS   64u /* as sgxws_pds_pix_alloc */
#define ALIGN_BLOCK 64u /* the streams' 64-byte slots */
#define ALIGN_DMA   32u /* a DMA source */
/* the draw's varying words to stderr (a probe tool, SGX_VARY_DUMP set) */
#define SGX544_VARY_DUMP_ENV "SGX_VARY_DUMP"

/* sgxws_target.pbe_format of a BGRA8888 target (sgx_resource_target): the
 * one the SGX544's frames store, the programs' word as it is
 * (SGX544_EOT_R0_CHAN_VAL_TARGET) */
#define S544_PBE_FORMAT_VAL_BGRA8888 0u

/* Code made per frame contents (the clear's colour, the target, a state
 * block): kept by its key, the oldest freed when the cache is full. */
#define CODE_CACHE        32u
#define CODE_KEY_WORDS    SGX544_TA_BLOCK_WORDS
/* the load's pixel task, by the render's size: a key of its own length (the clear's is 1
 * word, the end-of-tile task's 4) */
#define CODE_KEY_LOAD       0x10adu
#define CODE_KEY_LOAD_WORDS 3u
/* SGX_NO_LOAD=1: a render that doesn't clear starts from colour 0 (the old background) */
#define SGX544_NO_LOAD_ENV   "SGX_NO_LOAD"
/* SGX_LOAD_LOG=1: each render says whether its background loads or clears */
#define SGX544_LOAD_LOG_ENV  "SGX_LOAD_LOG"
/* SGX544_CLEAR_STREAM=1: a colour clear also goes in the TA stream as its
 * first object (a clear triangle with the fixed vertex task), as the stock
 * frame does, instead of only the 3D background object. A probe for the
 * missing-pixel glitch. */
#define SGX544_CLEAR_STREAM_ENV "SGX544_CLEAR_STREAM"
/* SGX544_BG_NOP=1 (with SGX544_CLEAR_STREAM): the background pixel task is
 * the nop task, so the TA stream's clear object is the only colour write. */
#define SGX544_BG_NOP_ENV    "SGX544_BG_NOP"
#define SGX544_CLEAR_VERTS   3u
#define SGX544_CLEAR_VERTS_DWORDS 4u
#define SGX544_CLEAR_STRIDE_BYTES 16u
#define SGX544_CLEAR_INDEX_BYTES  2u

struct code_entry {
   uint32_t key[CODE_KEY_WORDS];
   unsigned n_key;
   bool vertex;
   uint32_t va;
   unsigned age;
};

struct s544_draw {
   uint32_t use_vertex, use_fs;
   unsigned vs_temps, fs_temps;
   uint32_t verts_va, stride;
   unsigned attrs; /* vec4 attributes a vertex, stream k = attribute k */
   unsigned vs_out; /* the vertex program's output dwords */
   struct sgx544_iter iters[SGXWS_544_ITERS_MAX]; /* the fragment program's */
   struct sgx544_sample samples[SGX544_PDS_SAMPLES_MAX]; /* or its samples, no iterations */
   unsigned n_samples;
   unsigned sample_regs; /* the pa registers of all their texels */
   unsigned pa_used; /* the program's pa registers when more than its iterations fill */
   uint32_t sa[SGXWS_544_SA_MAX]; /* the pixel secondary's sa values, from sa_base */
   unsigned n_sa, sa_base;
   unsigned n_iters;
   uint8_t set_comps[SGXWS_544_ITERS_MAX]; /* the vertex program's sets */
   unsigned n_sets;
   uint32_t idx_va;
   unsigned n_idx;
   /* the draw's TA state: the ISP A word (its depth test), the cull, the
    * viewport group */
   uint32_t ispa;
   unsigned cull; /* SGX544_TA_BLOCK_MTE_CULL_VAL_* */
   float viewport[SGX544_TA_BLOCK_VIEWPORT_WORDS];
};

struct sgxws_544 {
   /* fixed code */
   uint32_t use_nop, use_eor, use_ta_terminate, use_ta_empty, use_clear_vs;
   struct code_entry cache[CODE_CACHE];
   unsigned age;
   /* the frame being recorded */
   uint32_t argb;
   bool colour_cleared; /* the frame starts from a colour clear: else its background loads the target */
   float depth;      /* the clear's depth, when depth_write */
   bool depth_write;
   unsigned n_draws;
   struct s544_draw draws[SGX544_TA_DRAWS_MAX];
   bool told_dropped, told_target;
   struct sgx544_frame f; /* the flush's */
};

static uint32_t
upload(struct sgxws_ctx *c, bool vertex, const uint32_t *w, unsigned words)
{
   return words ? sgxws_usse_upload(c, vertex, w, words / 2, NULL, 0) : 0;
}

/* the code for key, uploaded from w (words) when not cached */
static uint32_t
cached_code(struct sgxws_ctx *c, bool vertex, const uint32_t *key, unsigned n_key,
            const uint32_t *w, unsigned words)
{
   struct sgxws_544 *s = c->s544;
   struct code_entry *e, *old = &s->cache[0];

   for (unsigned i = 0; i < CODE_CACHE; i++) {
      e = &s->cache[i];
      if (e->va && e->vertex == vertex && e->n_key == n_key &&
          !memcmp(e->key, key, n_key * sizeof(*key))) {
         e->age = ++s->age;
         return e->va;
      }
      if (!e->va || (old->va && e->age < old->age))
         old = e;
   }
   /* (a render in flight may still run the old code: freed after it) */
   sgxws_code_free(c, old->va);
   memset(old, 0, sizeof(*old));
   old->va = upload(c, vertex, w, words);
   if (!old->va)
      return 0;
   memcpy(old->key, key, n_key * sizeof(*key));
   old->n_key = n_key;
   old->vertex = vertex;
   old->age = ++s->age;
   return old->va;
}

int
sgxws_544_init(struct sgxws_ctx *c)
{
   uint32_t w[SGX544_EOR_TASK_WORDS > SGX544_TA_TERM_TASK_WORDS ? SGX544_EOR_TASK_WORDS
                                                                : SGX544_TA_TERM_TASK_WORDS];
   uint32_t cv[SGX544_CLEAR_VERTEX_TASK_WORDS];
   struct sgxws_544 *s = calloc(1, sizeof(*s));

   if (!s)
      return -ENOMEM;
   c->s544 = s;
   s->use_nop = upload(c, false, w, sgx544_nop_task(w));
   s->use_eor = upload(c, false, w, sgx544_eor_task(w));
   s->use_ta_terminate = upload(c, true, w, sgx544_ta_terminate_task(w));
   s->use_ta_empty = upload(c, true, w, sgx544_ta_empty_task(w));
   s->use_clear_vs = upload(c, true, cv, sgx544_clear_vertex_task(cv));
   if (!s->use_nop || !s->use_eor || !s->use_ta_terminate || !s->use_ta_empty ||
       !s->use_clear_vs) {
      mesa_loge("sgx: SGX544: the frame's fixed tasks didn't assemble or load");
      return -ENOMEM;
   }
   return 0;
}

void
sgxws_544_fini(struct sgxws_ctx *c)
{
   free(c->s544);
   c->s544 = NULL;
}

void
sgxws_544_begin(struct sgxws_ctx *c)
{
   c->s544->argb = 0;
   c->s544->colour_cleared = false;
   c->s544->depth_write = false;
   c->s544->n_draws = 0;
}

int
sgxws_544_clear(struct sgxws_ctx *c, uint32_t argb, unsigned wmask, bool write_depth,
                float depth)
{
   struct sgxws_544 *s = c->s544;

   /* the clear is the frame's background: after draws, it starts a frame */
   if (s->n_draws) {
      struct sgxws_rt *rt = c->rt;
      struct sgxws_target t = c->target;
      int e;

      if ((e = sgxws_flush(c, 0)) || (e = sgxws_begin(c, rt, &t)))
         return e;
   }
   if (wmask && wmask != 0xf)
      mesa_logw("sgx: SGX544: a masked clear clears every channel (the background "
                "either loads or clears)");
   /* a depth-only clear keeps the colour clear the frame has, or its load of the target */
   if (wmask)
      s->argb = argb, s->colour_cleared = true;
   if (write_depth)
      s->depth = depth, s->depth_write = true;
   return 0;
}

uint32_t
sgxws_upload_usse2(struct sgxws_ctx *c, bool vertex, const uint64_t *code, unsigned n,
                   unsigned n_out)
{
   unsigned max = 2 * (n + 2 + MAX2(SGX544_CLEAR_PROGRAM_TAIL_NOPS, SGX544_TA_VERTEX_OUT_REGS)),
            words = 0;
   uint32_t *w = malloc(max * sizeof(*w)), va = 0;

   if (!w)
      return 0;
   if (vertex) {
      /* phas.i, the body, the unwritten outputs' limms, the vertex emit */
      words = sgx544_vertex_task(code, n, n_out, w, max);
   } else {
      /* the program as compiled (fa440700 first, nop [end] last), then
       * nops after the end, as the clear's */
      uint32_t clear[SGX544_CLEAR_PROGRAM_WORDS];
      const unsigned tail = 2 * SGX544_CLEAR_PROGRAM_TAIL_NOPS;

      for (unsigned i = 0; i < n; i++) {
         w[2 * i] = (uint32_t)code[i];
         w[2 * i + 1] = (uint32_t)(code[i] >> 32);
      }
      /* the clear program's tail of nops */
      if (sgx544_clear_program(0, clear)) {
         memcpy(w + 2 * n, clear + SGX544_CLEAR_PROGRAM_WORDS - tail, tail * sizeof(*w));
         words = 2 * n + tail;
      }
   }
   if (words)
      va = upload(c, vertex, w, words);
   free(w);
   return va;
}

/* half the default depth range [0, 1]: z's scale and offset */
#define DEPTH_RANGE_HALF 0.5f

/*
 * The MTE cull field of a draw (sgx544-a31.md rounds 36 and 38): the
 * winding to drop as the target's memory has it, y down the rows.
 * Gallium's front_ccw counts the winding the same way, after the viewport
 * and with y down, so the state tracker has already folded the target's y
 * direction in (a GL CCW front is front_ccw false on a texture, y scale
 * positive, and true on a window, y scale negative).
 */
static unsigned
mte_cull(const struct sgxws_state *st)
{
   if (st->cull == SGXWS_BACK)
      return st->front_ccw ? SGX544_TA_BLOCK_MTE_CULL_VAL_CW : SGX544_TA_BLOCK_MTE_CULL_VAL_CCW;
   if (st->cull == SGXWS_FRONT)
      return st->front_ccw ? SGX544_TA_BLOCK_MTE_CULL_VAL_CCW : SGX544_TA_BLOCK_MTE_CULL_VAL_CW;
   return SGX544_TA_BLOCK_MTE_CULL_VAL_NONE;
}

int
sgxws_544_draw(struct sgxws_ctx *c, const struct sgxws_draw *d)
{
   struct sgxws_544 *s = c->s544;
   const struct sgxws_prog *vs = d->vs, *fs = d->fs;
   struct s544_draw *r;
   unsigned attrs, n_idx;
   uint32_t *p;

   if (!vs || !fs || !vs->code || !fs->code || d->prim != SGXWS_TRIANGLES || !d->verts ||
       !vs->attr_dwords || vs->attr_dwords % 4) {
      mesa_loge("sgx: SGX544: only triangle lists of compiled programs from vertices "
                "in memory are drawn yet");
      return 0;
   }
   attrs = vs->attr_dwords / 4;
   n_idx = d->indices ? d->n_indices : d->count;
   if (attrs > SGX544_TA_STREAMS_MAX || n_idx < 3 || n_idx % 3) {
      mesa_loge("sgx: SGX544: a draw of %u attributes, %u indices: not drawn", attrs, n_idx);
      return 0;
   }
   if (s->n_draws == SGX544_TA_DRAWS_MAX) {
      /* LOUD STUB: the frame's draws go in one TA kick's stream, sized for
       * SGX544_TA_DRAWS_MAX of them. Past that a frame would need a mid-frame
       * flush that keeps the tile contents (the background load; nothing
       * known loads the target back). */
      if (!s->told_dropped)
         mesa_loge("sgx: SGX544: STUB: a frame holds %u draws; the next draw and the "
                   "rest of the frame's are NOT DRAWN (needs a background load for a "
                   "split frame)", SGX544_TA_DRAWS_MAX);
      s->told_dropped = true;
      return 0;
   }
   r = &s->draws[s->n_draws];
   *r = (struct s544_draw){
      .use_vertex = vs->code, .use_fs = fs->code,
      .vs_temps = vs->temps, .fs_temps = fs->temps,
      .stride = vs->attr_dwords * 4, .attrs = attrs, .n_idx = n_idx,
      .vs_out = vs->out_dwords, .n_iters = fs->n_iter544,
   };
   /* the depth test, the cull and the viewport; a draw with no state has
    * none and the target's whole viewport */
   r->ispa = sgx544_ispa(SGX544_ISPA_DCMP_VAL_ALWAYS, false);
   if (d->state) {
      const struct sgxws_state *st = d->state;

      if (st->depth_func)
         r->ispa = sgx544_ispa(st->depth_func - SGXWS_NEVER, st->depth_write);
      if (st->pass_type)
         r->ispa = (r->ispa & ~SGX544_ISPA_PASS_TYPE_MASK) |
                   FIELD_PREP(SGX544_ISPA_PASS_TYPE_MASK, st->pass_type);
      r->cull = mte_cull(st);
      sgx544_ta_viewport(st->vp_scale, st->vp_translate, r->viewport);
   } else {
      const float scale[3] = {c->rt->w / 2.0f, c->rt->h / 2.0f, DEPTH_RANGE_HALF};
      const float translate[3] = {c->rt->w / 2.0f, c->rt->h / 2.0f, DEPTH_RANGE_HALF};

      sgx544_ta_viewport(scale, translate, r->viewport);
   }
   {
      /* SGX544_DRAW_ISPA=<hex>: a probe override of the draw's ISP A word
       * (pass type, depth compare and write) */
      const char *ispa_env = getenv("SGX544_DRAW_ISPA");

      if (ispa_env)
         r->ispa = (uint32_t)strtoul(ispa_env, NULL, 16);
   }
   if (fs->n_iter544 > SGXWS_544_ITERS_MAX) {
      mesa_loge("sgx: SGX544: a fragment program of %u iterations: not drawn", fs->n_iter544);
      return 0;
   }
   if (fs->n_sample544) {
      /* a program that samples iterates nothing else, but for one varying beside one sample
       * (one DOUTI does both, round 47) */
      bool mixed = fs->n_iter544 == 1 && fs->n_sample544 == 1;

      if ((fs->n_iter544 && !mixed) || fs->n_sample544 > SGX544_PDS_SAMPLES_MAX || !d->tex) {
         mesa_loge("sgx: SGX544: a fragment program of %u samples and %u iterations: not drawn",
                   fs->n_sample544, fs->n_iter544);
         return 0;
      }
      r->n_samples = fs->n_sample544;
      for (unsigned k = 0; k < r->n_samples; k++) {
         r->samples[k].set = fs->sample544[k].set;
         r->samples[k].proj = fs->sample544[k].proj;
         r->samples[k].cube = fs->sample544[k].cube;
         r->samples[k].f16 = fs->sample544[k].regs == SGX544_SAMPLE_F16_REGS;
         r->sample_regs += fs->sample544[k].regs ? fs->sample544[k].regs : 1;
         memcpy(r->samples[k].tex, d->tex[k], sizeof(r->samples[k].tex));
      }
      if (mixed) {
         const struct sgxws_iter544 *it = &fs->iter544[0];

         r->samples[0].iterate = true;
         r->samples[0].iter_f16 = it->f16;
         r->samples[0].iter_set = it->set;
         r->samples[0].iter_comps = it->comps;
         r->sample_regs += it->f16 ? it->comps / 2 : it->comps;
      }
   }
   for (unsigned k = 0; k < fs->n_iter544; k++)
      r->iters[k] = (struct sgx544_iter){fs->iter544[k].set, fs->iter544[k].comps};
   r->pa_used = fs->pa544;
   r->n_sa = MIN2(fs->n_sa544, SGXWS_544_SA_MAX);
   r->sa_base = fs->sa544_base;
   memcpy(r->sa, fs->sa544, sizeof(r->sa));
   for (unsigned k = 0; k < SGXWS_544_ITERS_MAX && vs->set_comps544[k]; k++)
      r->set_comps[r->n_sets++] = vs->set_comps544[k];
   /* the vertices and 16-bit indices, in this frame's general ring */
   r->verts_va = sgxws_frame_alloc(c, SGXWS_FRAME_GEN, d->count * r->stride, ALIGN_DMA, &p);
   if (!r->verts_va)
      return -ENOMEM;
   memcpy(p, d->verts, d->count * r->stride);
   r->idx_va = sgxws_frame_alloc(c, SGXWS_FRAME_GEN, n_idx * SGX544_INDEX_BYTES, ALIGN_DMA, &p);
   if (!r->idx_va)
      return -ENOMEM;
   for (unsigned i = 0; i < n_idx; i++)
      ((uint16_t *)p)[i] = d->indices ? d->indices[i] : (uint16_t)i;
   s->n_draws++;
   c->draws++;
   return 0;
}

/* words placed in a frame ring: the address, 0 if it's full */
static uint32_t
place(struct sgxws_ctx *c, enum sgxws_frame_mem m, const uint32_t *w, unsigned words,
      unsigned min_bytes, uint32_t align)
{
   unsigned bytes = MAX2(words * 4, min_bytes);
   uint32_t *p, va = sgxws_frame_alloc(c, m, bytes, align, &p);

   if (va) {
      memset(p, 0, bytes);
      memcpy(p, w, words * 4);
   }
   return va;
}

/* room for words to be put there later */
static uint32_t
reserve(struct sgxws_ctx *c, enum sgxws_frame_mem m, unsigned bytes, uint32_t align)
{
   uint32_t *p;

   return sgxws_frame_alloc(c, m, bytes, align, &p);
}

static void
put(struct sgxws_ctx *c, enum sgxws_frame_mem m, uint32_t va, const uint32_t *w,
    unsigned words)
{
   memcpy(sgxws_frame_ptr(c, m, va), w, words * 4);
}

int
sgxws_544_build(struct sgxws_ctx *c)
{
   struct sgxws_544 *s = c->s544;
   struct sgx544_frame *f = &s->f;
   const struct sgxws_dev *dev = c->dev;
   const unsigned bg_pds_bytes = SGX544_RENDER_BG_PDS_ROWS * SGX544_PDS_ROW_WORDS * 4;
   uint32_t w[SGX544_LOAD_PROGRAM_WORDS > SGX544_CLEAR_PROGRAM_WORDS ? SGX544_LOAD_PROGRAM_WORDS
                                                                     : SGX544_CLEAR_PROGRAM_WORDS],
      key[4];
   struct sgx544_tiling tl;
   unsigned n;
   int e;

   if (sgxws_target_twiddled(&c->target) || c->target.samples > 1) {
      if (!s->told_target)
         mesa_loge("sgx: SGX544: the end-of-tile task writes rows of one sample: a "
                   "twiddled or 4x target is not rendered");
      s->told_target = true;
      return -ENOTSUP;
   }
   if (c->target.pbe_format != S544_PBE_FORMAT_VAL_BGRA8888) {
      mesa_loge("sgx: SGX544: a target of PBE format %u is not rendered (the "
                "programs write BGRA8888, stored as it is)", c->target.pbe_format);
      return -ENOTSUP;
   }
   /* the rows are stride pixels apart (an NPOT target's is its width rounded up to 8): the
    * end-of-tile task's pitch field, 8-byte units less one (sgx544-a31.md round 15), so an even
    * stride and one at least as wide as the render */
   if (c->target.stride < c->rt->w || c->target.stride % 2) {
      mesa_loge("sgx: SGX544: a target of pitch %u for a render %u wide is not rendered "
                "(the end-of-tile task's pitch is an even number of pixels, at least the width)", c->target.stride, c->rt->w);
      return -ENOTSUP;
   }
   memset(f, 0, sizeof(*f));
   f->width = c->rt->w;
   f->height = c->rt->h;
   f->clear_argb = s->argb;
   /* a render that keeps the target's colour loads it as its background (SGX_NO_LOAD=1: the
    * clear to colour 0 instead, as before the load) */
   f->load = !s->colour_cleared && c->target.tex544[SGX544_TEX_T2_INDEX] &&
             !getenv(SGX544_NO_LOAD_ENV);
   memcpy(f->load_tex, c->target.tex544, sizeof(f->load_tex));
   /* a colour clear can also be the TA stream's first object (a probe) */
   bool clear_stream = !f->load && getenv(SGX544_CLEAR_STREAM_ENV) &&
                       s->n_draws < SGX544_TA_DRAWS_MAX;
   unsigned n_total = s->n_draws + (clear_stream ? 1u : 0u);

   f->bg_nop = clear_stream && getenv(SGX544_BG_NOP_ENV);
   if (getenv(SGX544_LOAD_LOG_ENV))
      mesa_logi("sgx: SGX544: render %ux%u at %08x: %s (colour cleared %d), T0-T3 %08x %08x %08x %08x",
                f->width, f->height, c->target.va, f->load ? "the background loads the target" : "the background clears",
                s->colour_cleared, f->load_tex[0], f->load_tex[1], f->load_tex[2], f->load_tex[3]);
   f->clear_depth = s->depth;
   f->clear_depth_write = s->depth_write;
   f->code = (struct sgx544_code_heap){
      .base = dev->heap_base[SGX_HEAP_PIXSHADER],
      .window_log2 = dev->usse_window_log2,
      .base_index = dev->usse_base_index[0],
   };
   f->vcode = (struct sgx544_code_heap){
      .base = dev->heap_base[SGX_HEAP_VTXSHADER],
      .window_log2 = dev->usse_window_log2,
      .base_index = dev->usse_base_index[1],
   };
   if (!sgx544_tiling(f->width, f->height, &tl)) {
      mesa_loge("sgx: SGX544: a %ux%u target is past the %u pixels a side run",
                f->width, f->height, SGX544_TARGET_PX_MAX);
      return -E2BIG;
   }

   /* the code: the fixed tasks, the clear's by colour, the end-of-tile
    * task's by target */
   f->va.target = c->target.va;
   f->va.use_nop = s->use_nop;
   f->va.use_eor = s->use_eor;
   f->va.use_ta_terminate = s->use_ta_terminate;
   f->va.use_ta_empty = s->use_ta_empty;
   if (f->load) {
      key[0] = CODE_KEY_LOAD, key[1] = f->width, key[2] = f->height;
      n = sgx544_load_program(f->width, f->height, w);
      f->va.use_pixel = cached_code(c, false, key, CODE_KEY_LOAD_WORDS, w, n);
   } else {
      key[0] = f->clear_argb;
      n = sgx544_clear_program(f->clear_argb, w);
      f->va.use_pixel = cached_code(c, false, key, 1, w, n);
   }
   key[0] = f->va.target, key[1] = f->width, key[2] = f->height, key[3] = c->target.stride;
   n = sgx544_eot_task(f->va.target, f->width, f->height, c->target.stride, w);
   f->va.use_eot = cached_code(c, false, key, 4, w, n);
   if (!f->va.use_pixel || !f->va.use_eot)
      return -ENOMEM;

   /* the places: the background block first, the region array, streams
    * and object above it in the same ring (offsets from its 1 MiB) */
   f->va.bg_block = reserve(c, SGXWS_FRAME_GEN, SGX544_BG_BLOCK_BYTES, ALIGN_BLOCK);
   /* room for every core's array (sgx544_region_cores) */
   f->va.region_headers = reserve(c, SGXWS_FRAME_GEN,
                                  SGX544_TA_CORES * sgx544_region_core_bytes(&tl),
                                  ALIGN_BLOCK);
   f->va.streams = reserve(c, SGXWS_FRAME_GEN,
                           tl.tiles_x * tl.tiles_y * SGX544_STREAM_STRIDE_BYTES, ALIGN_BLOCK);
   f->va.object = reserve(c, SGXWS_FRAME_GEN, SGX544_OBJ_WORDS * 4, ALIGN_BLOCK);
   f->va.pds_secondary = reserve(c, SGXWS_FRAME_PDS_PIX,
                                 MAX2(SGX544_BG_SECONDARY_WORDS_MAX * 4, bg_pds_bytes), ALIGN_PDS);
   f->va.pds_primary = reserve(c, SGXWS_FRAME_PDS_PIX,
                               MAX2(SGX544_PRIMARY_WORDS * 4, bg_pds_bytes), ALIGN_PDS);
   f->va.pds_event = reserve(c, SGXWS_FRAME_PDS_PIX, SGX544_PE_WORDS * 4, ALIGN_PDS);
   if (!f->va.bg_block || !f->va.region_headers || !f->va.streams || !f->va.object ||
       !f->va.pds_secondary || !f->va.pds_primary || !f->va.pds_event)
      return -ENOMEM;

   /* the TA stage: each draw's object runs its fragment program through a
    * primary program of its own, under the background's secondary */
   /* every frame runs the TA pass, the terminate frame alone when there
    * is no draw: a render with no TA pass (our region array and streams)
    * times out from 512 x 512 (16 x 16 tiles) on, 64 x 64 is right, and
    * a frame with the pass is right at 2048 x 1536 (sgx544-a31.md round
    * 37) */
   f->ta_pass = true;
   if (f->ta_pass) {
      f->va.pds_ta_terminate = reserve(c, SGXWS_FRAME_PDS_VTX, SGX544_TA_WK_PDS_WORDS * 4,
                                       ALIGN_PDS);
      f->va.pds_ta_update = reserve(c, SGXWS_FRAME_PDS_VTX, SGX544_TA_WK_PDS_WORDS * 4,
                                    ALIGN_PDS);
      f->va.pds_ta_empty = reserve(c, SGXWS_FRAME_PDS_VTX, SGX544_TA_DOUTU_PDS_WORDS * 4,
                                   ALIGN_PDS);
      if (!f->va.pds_ta_terminate || !f->va.pds_ta_update || !f->va.pds_ta_empty)
         return -ENOMEM;
   }
   f->n_draws = n_total;
   if (f->ta_pass) {
      f->va.stream = reserve(c, SGXWS_FRAME_VDM, SGX544_TA_STREAM_WORDS(n_total) * 4,
                             ALIGN_BLOCK);
      if (!f->va.stream)
         return -ENOMEM;
   }
   /* the clear as the TA stream's first object: a triangle over the whole
    * target, its own full-target viewport (clip coordinates), the clear pixel
    * program and the fixed vertex task */
   struct s544_draw clear_draw;
   memset(&clear_draw, 0, sizeof(clear_draw));
   if (clear_stream) {
      static const float cv[SGX544_CLEAR_VERTS][SGX544_CLEAR_VERTS_DWORDS] = {
         {-1.0f, -1.0f, 0.0f, 1.0f},
         {3.0f, -1.0f, 0.0f, 1.0f},
         {-1.0f, 3.0f, 0.0f, 1.0f},
      };
      const float scale[3] = {f->width / 2.0f, f->height / 2.0f, 0.5f};
      const float translate[3] = {f->width / 2.0f, f->height / 2.0f, 0.5f};
      uint32_t *p;
      uint32_t verts_va = sgxws_frame_alloc(c, SGXWS_FRAME_GEN,
                                            SGX544_CLEAR_VERTS * SGX544_CLEAR_STRIDE_BYTES,
                                            ALIGN_DMA, &p);

      if (!verts_va)
         return -ENOMEM;
      memcpy(p, cv, sizeof(cv));
      uint32_t idx_va = sgxws_frame_alloc(c, SGXWS_FRAME_GEN,
                                          SGX544_CLEAR_VERTS * SGX544_CLEAR_INDEX_BYTES,
                                          ALIGN_DMA, &p);

      if (!idx_va)
         return -ENOMEM;
      ((uint16_t *)p)[0] = 0;
      ((uint16_t *)p)[1] = 1;
      ((uint16_t *)p)[2] = 2;
      clear_draw.use_vertex = s->use_clear_vs;
      clear_draw.use_fs = f->va.use_pixel;
      clear_draw.vs_temps = 0;
      clear_draw.fs_temps = 0;
      clear_draw.verts_va = verts_va;
      clear_draw.stride = SGX544_CLEAR_STRIDE_BYTES;
      clear_draw.attrs = 1;
      clear_draw.vs_out = SGX544_CLEAR_VERTEX_OUT_REGS;
      clear_draw.idx_va = idx_va;
      clear_draw.n_idx = SGX544_CLEAR_VERTS;
      clear_draw.ispa = sgx544_ispa(SGX544_ISPA_DCMP_VAL_ALWAYS, false);
      clear_draw.cull = SGX544_TA_BLOCK_MTE_CULL_VAL_NONE;
      sgx544_ta_viewport(scale, translate, clear_draw.viewport);
   }
   bool ta_clip = getenv("SGX544_TA_CLIP") != NULL;
   uint32_t last_block[SGX544_TA_BLOCK_CLIP_WORDS] = {0};
   for (unsigned i = 0; i < n_total; i++) {
      const struct s544_draw *r = (clear_stream && i == 0) ? &clear_draw
                                                           : &s->draws[clear_stream ? i - 1 : i];
      struct sgx544_ta_draw *d = &f->draws[i];
      uint32_t pri[SGX544_PRIMARY_SAMPLED_WORDS_MAX], pds[SGX544_OBJ_PDS_WORDS];
      uint32_t block[SGX544_TA_BLOCK_CLIP_WORDS], task[SGX544_TA_STATE_TASK_WORDS], pri_va;
      unsigned block_shift = ta_clip ? SGX544_TA_BLOCK_CLIP_WORDS_N : 0;
      /* SGX_FS_DOUTU_TEMPS_EXTRA=N and SGX_FS_WINDOW_EXTRA=N (probes): the DOUTU word's temporaries
       * count, or the pctl window, gets N registers more than the program needs, to show which
       * of the two the hardware allocates by */
      const char *doutu_extra = getenv("SGX_FS_DOUTU_TEMPS_EXTRA");
      const char *window_extra = getenv("SGX_FS_WINDOW_EXTRA");
      uint32_t task_w0 = sgx544_doutu_w0(&f->code, r->use_fs,
                                         r->fs_temps + (doutu_extra ? (unsigned)atoi(doutu_extra) : 0));
      unsigned pri_words = SGX544_PRIMARY_WORDS, pa_regs = 0;

      unsigned pri_data_words = SGX544_PRIMARY_DATA_ROWS * SGX544_PDS_ROW_WORDS;

      for (unsigned k = 0; k < r->n_iters; k++)
         pa_regs += r->iters[k].comps;
      if (!r->n_samples && r->pa_used > pa_regs)
         pa_regs = r->pa_used;
      if (r->n_samples) {
         /* a sample's texel is one pa register (packed U8) */
         pa_regs = r->sample_regs;
         pri_words = sgx544_primary_sampled(task_w0, r->samples, r->n_samples, pri,
                                            &pri_data_words);
         if (!pri_words) {
            mesa_loge("sgx: SGX544: a fragment program's %u samples are out of range",
                      r->n_samples);
            return -EINVAL;
         }
      } else if (r->n_iters) {
         /* a DOUTI a set, each landing after the last, no sample */
         pri_words = sgx544_primary_iterated(task_w0, r->iters, r->n_iters, pri);
         if (!pri_words) {
            mesa_loge("sgx: SGX544: a fragment program's %u iterations are out of range "
                      "(at most %u sets)", r->n_iters, SGX544_PRIMARY_DOUTIS_MAX);
            return -EINVAL;
         }
      } else {
         sgx544_primary_untextured(task_w0, pri);
      }
      pri_va = place(c, SGXWS_FRAME_PDS_PIX, pri, pri_words, 0, ALIGN_PDS);
      if (!pri_va)
         return -ENOMEM;
      pds[SGX544_OBJ_SECONDARY_WORD] = sgx544_pds_state_word(f->va.pds_secondary);
      if (r->n_sa) {
         /* this draw's own secondary: its values into sa, then the nop task (b17 of the pixel
          * control says there is one) */
         uint32_t sw[SGX544_PIXEL_SECONDARY_WORDS_MAX];
         unsigned n_sw = sgx544_pixel_secondary(r->sa, r->sa_base, r->n_sa,
                                                sgx544_doutu_w0(&f->code, f->va.use_nop, 0), sw);
         uint32_t sva = n_sw ? place(c, SGXWS_FRAME_PDS_PIX, sw, n_sw, 0, ALIGN_PDS) : 0;

         if (!sva)
            return -ENOMEM;
         pds[SGX544_OBJ_SECONDARY_WORD] = sgx544_pds_state_word(sva);
      }
      unsigned win_temps = r->fs_temps;

      if (window_extra) {
         unsigned room = SGX544_PCTL_WINDOW_UNITS_MAX * SGX544_PCTL_WINDOW_REGS_PER_UNIT;
         unsigned used = r->fs_temps + MAX2(pa_regs, SGX544_PIXEL_TASK_PA_REGS);

         /* never past the window the field reaches */
         win_temps += MIN2((unsigned)atoi(window_extra), room > used ? room - used : 0);
      }
      if (!sgx544_pctl_iterated(win_temps, pa_regs,
                                r->n_samples ? (r->samples[0].iterate && !r->samples[0].iter_f16 ? 2 : 1)
                                             : r->n_iters,
                                &pds[SGX544_OBJ_PCTL_WORD])) {
         mesa_loge("sgx: SGX544: a fragment program of %u temporaries and %u iterated "
                   "registers is past the pixel task's window", r->fs_temps, pa_regs);
         return -E2BIG;
      }
      if (r->n_sa)
         pds[SGX544_OBJ_PCTL_WORD] |= SGX544_PCTL_SECONDARY_FLAG;
      pds[SGX544_OBJ_PRIMARY_WORD] = r->n_samples ? sgx544_pds_sized_word(pri_va, pri_data_words)
                                                      : sgx544_pds_primary_word(pri_va);
      memset(block, 0, sizeof(block));
      if (ta_clip)
         sgx544_ta_block_clip(pds, r->viewport, r->cull, f->width, f->height, block);
      else
         sgx544_ta_block(pds, r->viewport, r->cull, block);
      block[SGX544_TA_BLOCK_ISPA_WORD] = r->ispa;
      if (r->n_iters || r->n_samples) {
         /* the vertex program's sets go through as they are, sized by
          * the set sizes word */
         block[SGX544_TA_BLOCK_OUTSEL_WORD + block_shift] =
            FIELD_PREP(SGX544_TA_BLOCK_OUTSEL_DWORDS_MASK, r->vs_out) |
            SGX544_TA_BLOCK_OUTSEL_RAW_SETS;
         if (!sgx544_ta_sets(r->set_comps, r->n_sets,
                             &block[SGX544_TA_BLOCK_TSP_WORD + block_shift])) {
            mesa_loge("sgx: SGX544: a vertex program set size with no TA code: not drawn");
            return -EINVAL;
         }
         if (getenv(SGX544_VARY_DUMP_ENV)) {
            fprintf(stderr, "sgx vary: draw %u: vs_out %u, %u sets (", i, r->vs_out, r->n_sets);
            for (unsigned k = 0; k < r->n_sets; k++)
               fprintf(stderr, " %u", r->set_comps[k]);
            fprintf(stderr, " ), TA set sizes 0x%08x, outsel 0x%08x; primary",
                    block[SGX544_TA_BLOCK_TSP_WORD + block_shift],
                    block[SGX544_TA_BLOCK_OUTSEL_WORD + block_shift]);
            for (unsigned k = 0; k < pri_words; k++)
               fprintf(stderr, " %08x", pri[k]);
            fprintf(stderr, "\n");
         }
      }
      /* a draw whose state but its programs is the last draw's sends the
       * PDS group alone (round 34); the first draw the whole block */
      if (i && sgx544_ta_block_same_state_n(block, last_block,
                                            ta_clip ? SGX544_TA_BLOCK_CLIP_WORDS
                                                    : SGX544_TA_BLOCK_WORDS)) {
         uint32_t short_block[SGX544_TA_SHORT_BLOCK_WORDS];

         sgx544_ta_short_block(block, short_block);
         d->block_words = SGX544_TA_SHORT_BLOCK_WORDS;
         n = sgx544_ta_state_task(short_block, d->block_words, task);
         d->use_state = cached_code(c, true, short_block, d->block_words, task, n);
      } else {
         d->block_words = ta_clip ? SGX544_TA_BLOCK_CLIP_WORDS : SGX544_TA_BLOCK_WORDS;
         n = sgx544_ta_state_task(block, d->block_words, task);
         d->use_state = cached_code(c, true, block, d->block_words, task, n);
      }
      memcpy(last_block, block, sizeof(last_block));
      d->n_streams = r->attrs;
      for (unsigned k = 0; k < r->attrs; k++)
         d->streams[k] = (struct sgx544_vertex_stream){
            .va = r->verts_va + 16 * k, .stride = r->stride, .dwords = 4, .reg = 4 * k,
         };
      d->idx_va = r->idx_va;
      d->n_idx = r->n_idx;
      d->use_vertex = r->use_vertex;
      d->vs_temps = r->vs_temps;
      d->vs_out = (r->n_iters || r->n_samples) ? r->vs_out : 0;
      d->pds_state = reserve(c, SGXWS_FRAME_PDS_VTX, SGX544_TA_DOUTU_PDS_WORDS * 4, ALIGN_PDS);
      d->pds_vertex = reserve(c, SGXWS_FRAME_PDS_VTX, SGX544_VERTEX_PDS_WORDS_MAX * 4,
                              ALIGN_PDS);
      if (!d->use_state || !d->pds_state || !d->pds_vertex)
         return -ENOMEM;
   }

   if ((e = sgx544_frame_ta(f)) || (e = sgx544_frame_3d(f)) ||
       (e = sgx544_frame_clear_objects(f)))
      return e;

   /* the words where they go */
   put(c, SGXWS_FRAME_GEN, f->va.bg_block, f->bg, SGX544_BG_WORDS);
   for (unsigned k = 0; k < f->region_cores; k++)
      put(c, SGXWS_FRAME_GEN, f->va.region_headers + k * f->job.region_core_stride, f->rgn,
          f->tiling.entries * SGX544_RGN_ENTRY_WORDS);
   put(c, SGXWS_FRAME_GEN, f->va.streams, f->streams, f->n_streams * SGX544_STREAM_STRIDE_WORDS);
   put(c, SGXWS_FRAME_GEN, f->va.object, f->object, SGX544_OBJ_WORDS);
   put(c, SGXWS_FRAME_PDS_PIX, f->va.pds_secondary, f->secondary, f->n_secondary);
   put(c, SGXWS_FRAME_PDS_PIX, f->va.pds_primary, f->primary, SGX544_PRIMARY_WORDS);
   put(c, SGXWS_FRAME_PDS_PIX, f->va.pds_event, f->pixel_event, SGX544_PE_WORDS);
   if (f->ta_pass) {
      put(c, SGXWS_FRAME_PDS_VTX, f->va.pds_ta_terminate, f->ta_terminate,
          SGX544_TA_WK_PDS_WORDS);
      put(c, SGXWS_FRAME_PDS_VTX, f->va.pds_ta_update, f->ta_update, SGX544_TA_WK_PDS_WORDS);
      put(c, SGXWS_FRAME_PDS_VTX, f->va.pds_ta_empty, f->ta_empty, SGX544_TA_DOUTU_PDS_WORDS);
   }
   for (unsigned i = 0; i < f->n_draws; i++) {
      const struct sgx544_ta_draw *d = &f->draws[i];

      put(c, SGXWS_FRAME_PDS_VTX, d->pds_state, d->state_pds, SGX544_TA_DOUTU_PDS_WORDS);
      put(c, SGXWS_FRAME_PDS_VTX, d->pds_vertex, d->vertex_pds, d->n_vertex_pds);
   }
   if (f->ta_pass)
      put(c, SGXWS_FRAME_VDM, f->va.stream, f->vdm, f->n_vdm);
   c->sgx544_job = f->job;
   return 0;
}
