/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/*
 * SGX_DEBUG=fprint on the SGX544 winsys recorder, without a GPU: a fake
 * backend gives every buffer a different address between two runs, and the
 * same draw's fingerprint must stay the same.  Changing a shader word, a
 * state field, a texture word, a vertex or an index must change it, and
 * SGX_DEBUG=nosubmit must build and hash without calling kick or waiting.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgx_fprint.h"
#include "sgx_frame.h"
#include "sgx_tex544.h"

static int failures;

#define CHECK(cond, ...)                                                                   \
   do {                                                                                    \
      if (!(cond)) {                                                                       \
         printf("FAIL %s:%d: ", __func__, __LINE__);                                       \
         printf(__VA_ARGS__);                                                              \
         printf("\n");                                                                     \
         failures++;                                                                       \
      }                                                                                    \
   } while (0)

struct fake_dev {
   struct sgxws_dev base;
   uint32_t next_va[16];
   unsigned kicks, waits;
};

static const struct sgxws_kif fake_kif;

static uint32_t
align_up(uint32_t v, uint32_t align)
{
   return (v + align - 1) & ~(align - 1);
}

static int
fake_bo_alloc(struct sgxws_dev *d, struct sgxws_bo *bo, enum sgx_heap heap,
              uint32_t attribs, uint32_t size, uint32_t align)
{
   struct fake_dev *fd = (struct fake_dev *)d;
   struct sgxws_bo_impl *impl = calloc(1, sizeof(*impl));
   uint32_t a = align < 0x1000 ? 0x1000 : align;
   uint32_t sz = align_up(size ? size : 4, 0x1000);
   uint32_t va = align_up(fd->next_va[heap], a);

   (void)attribs;
   if (!impl)
      return -1;
   fd->next_va[heap] = va + sz;
   impl->kif = &fake_kif;
   impl->size = sz;
   bo->va = va;
   bo->map = calloc(1, sz);
   if (!bo->map) {
      free(impl);
      return -1;
   }
   bo->impl = impl;
   return 0;
}

static void
fake_bo_free(struct sgxws_dev *d, struct sgxws_bo *bo)
{
   (void)d;
   if (!bo->impl)
      return;
   free(bo->map);
   free(bo->impl);
}

static int
fake_bo_wait(const struct sgxws_bo *bo, unsigned timeout_ms)
{
   (void)bo;
   (void)timeout_ms;
   return 0;
}

static int
fake_ctx_init(struct sgxws_ctx *c)
{
   (void)c;
   return 0;
}

static void
fake_ctx_fini(struct sgxws_ctx *c)
{
   (void)c;
}

static int
fake_rt_init(struct sgxws_ctx *c, struct sgxws_rt *rt)
{
   (void)c;
   (void)rt;
   return 0;
}

static void
fake_rt_fini(struct sgxws_ctx *c, struct sgxws_rt *rt)
{
   (void)c;
   (void)rt;
}

static int
fake_kick(struct sgxws_ctx *c, uint32_t seq)
{
   struct fake_dev *fd = (struct fake_dev *)c->dev;

   (void)seq;
   fd->kicks++;
   return 0;
}

static int
fake_wait_seq(struct sgxws_ctx *c, uint32_t seq, unsigned timeout_ms)
{
   struct fake_dev *fd = (struct fake_dev *)c->dev;

   (void)seq;
   (void)timeout_ms;
   fd->waits++;
   return 0;
}

static void
fake_dev_destroy(struct sgxws_dev *d)
{
   (void)d;
}

static const struct sgxws_kif fake_kif = {
   .name = "fake",
   .dev_destroy = fake_dev_destroy,
   .bo_alloc = fake_bo_alloc,
   .bo_free = fake_bo_free,
   .bo_wait = fake_bo_wait,
   .ctx_init = fake_ctx_init,
   .ctx_fini = fake_ctx_fini,
   .rt_init = fake_rt_init,
   .rt_fini = fake_rt_fini,
   .kick = fake_kick,
   .wait_seq = fake_wait_seq,
};

/* the backend's entry point sgxws_dev_create refers to; never called here */
int
sgxws_powervr_sgx_dev_create(int fd, const struct sgxws_dev_options *opts,
                             struct sgxws_dev **d)
{
   (void)fd;
   (void)opts;
   (void)d;
   return -ENODEV;
}

static const struct sgx_core fake_core = {
   .name = "fake SGX544",
   .id = 0x0119,
   .rev_min = 0x00010105,
   .rev_max = 0x00010105,
   .usse = SGX_USSE2,
   .host_tiled = false,
   .dma_chunk_dwords = 16,
   .rt_max_samples = 1,
};

#define FAKE_SLOTS          2u
#define FAKE_WINDOW_LOG2    19u
#define FAKE_VTX_BASE_INDEX 10u
#define FAKE_TARGET_W       64u
#define FAKE_TARGET_H       64u
#define FAKE_TARGET_STRIDE  64u

static void
fake_dev_init(struct fake_dev *fd, unsigned variant, bool nosubmit)
{
   static const uint32_t bases[16] = {
      [SGX_HEAP_GENERAL] = 0x30000000u,
      [SGX_HEAP_TADATA] = 0x30100000u,
      [SGX_HEAP_KDATA] = 0x30200000u,
      [SGX_HEAP_PIXSHADER] = 0x37000000u,
      [SGX_HEAP_VTXSHADER] = 0x38000000u,
      [SGX_HEAP_PDSPIXEL] = 0x2e000000u,
      [SGX_HEAP_PDSVERTEX] = 0x2e800000u,
      [SGX_HEAP_SYNC] = 0x30300000u,
      [SGX_HEAP_3DPARAMS] = 0x30400000u,
      [SGX_HEAP_TEXTURE] = 0xf0000000u,
   };

   memset(fd, 0, sizeof(*fd));
   fd->base.kif = &fake_kif;
   fd->base.core = &fake_core;
   fd->base.slots = FAKE_SLOTS;
   fd->base.grow_rings = false;
   fd->base.fprint = true;
   fd->base.nosubmit = nosubmit;
   fd->base.info.rt_max_samples = 1;
   fd->base.usse_window_log2 = FAKE_WINDOW_LOG2;
   fd->base.usse_base_index[0] = 0;
   fd->base.usse_base_index[1] = FAKE_VTX_BASE_INDEX;
   for (unsigned h = 0; h < 16; h++) {
      uint32_t off = variant ? 0x400000u : 0x1000u;

      fd->base.heap_base[h] = bases[h];
      if (h == SGX_HEAP_PIXSHADER || h == SGX_HEAP_VTXSHADER)
         off = variant ? 0x20000u : 0x10000u;
      fd->next_va[h] = bases[h] + off;
   }
}

struct draw_params {
   uint32_t target_va;
   uint32_t tex[SGX544_TEX_WORDS_PER_SAMPLE];
   uint64_t vs_code[1];
   uint64_t fs_code[2];
   uint32_t vertex_word;
   uint16_t indices[3];
   bool indexed;
   uint32_t color_mask;
   float vp_scale0;
   uint32_t depth_func;
   uint32_t clear_argb;
   bool clear;
   bool sample;
   uint32_t sample_tex[SGX544_TEX_WORDS_PER_SAMPLE];
   uint64_t tex_fprint;
   bool spill;
   uint32_t spill_sa, spill_dwords, spill_slot, spill_keys;
};

static void
params_default(struct draw_params *p)
{
   memset(p, 0, sizeof(*p));
   p->target_va = 0x10200000u;
   p->tex[0] = 0x1000u;
   p->tex[1] = 0x2000u;
   p->tex[2] = 0x10100000u;
   p->tex[3] = 0x3000u;
   p->vs_code[0] = 0x1111111122222222ull;
   p->fs_code[0] = 0x3333333344444444ull;
   p->fs_code[1] = 0x5555555566666666ull;
   p->vertex_word = 0x3f000000u;
   p->indices[0] = 0;
   p->indices[1] = 1;
   p->indices[2] = 2;
   p->color_mask = 0xf;
   p->vp_scale0 = 32.0f;
   p->depth_func = SGXWS_LESS;
   p->clear_argb = 0xff00ff00u;
}

struct run_result {
   uint64_t hash;
   unsigned n_fprints;
   unsigned kicks, waits;
   unsigned done_seq, kicks_seq;
   int wait_rc;
};

static void
run_draw(const struct draw_params *p, unsigned variant, bool nosubmit,
         struct run_result *out)
{
   struct fake_dev fd;
   struct sgxws_ctx *c;
   struct sgxws_rt *rt;
   struct sgxws_target t = {0};
   struct sgxws_prog vs = {0}, fs = {0};
   struct sgxws_state st = {0};
   struct sgxws_draw d = {0};
   float v1x;
   float verts[3][4] = {
      {0.0f, 0.0f, 0.5f, 1.0f},
      {0.0f, 0.0f, 0.5f, 1.0f},
      {0.0f, 1.0f, 0.5f, 1.0f},
   };
   uint32_t zero[1] = {0};
   uint32_t sample_tex[1][SGX544_TEX_WORDS_PER_SAMPLE];
   uint64_t sample_fprint[1] = {0};

   memset(out, 0, sizeof(*out));
   memcpy(&v1x, &p->vertex_word, sizeof(v1x));
   verts[1][0] = v1x;
   fake_dev_init(&fd, variant, nosubmit);
   c = sgxws_ctx_create(&fd.base, 0);
   CHECK(c != NULL, "ctx create");
   if (!c)
      return;
   rt = sgxws_rt_create(c, FAKE_TARGET_W, FAKE_TARGET_H);
   CHECK(rt != NULL, "rt create");
   if (!rt) {
      sgxws_ctx_destroy(c);
      return;
   }
   t.va = p->target_va;
   t.stride = FAKE_TARGET_STRIDE;
   t.pbe_format = 0;
   t.t1_format = 0x0cu;
   t.t1_layout = 6;
   t.samples = 1;
   memcpy(t.tex544, p->tex, sizeof(t.tex544));

   vs.vertex = true;
   vs.temps = 4;
   vs.attr_dwords = 4;
   vs.out_dwords = 4;
   vs.code = sgxws_upload_usse2(c, true, p->vs_code, 1, 4, &vs.code_fprint);
   fs.vertex = false;
   fs.temps = 4;
   if (p->spill) {
      fs.spill_sa544 = p->spill_sa;
      fs.spill_dwords544 = p->spill_dwords;
      fs.spill_slot_bytes544 = p->spill_slot;
      fs.spill_keys544 = p->spill_keys;
   }
   if (p->sample) {
      fs.n_sample544 = 1;
      fs.sample544[0] = (struct sgxws_sample544){.set = 0, .unit = 0, .regs = 1};
      memcpy(sample_tex[0], p->sample_tex, sizeof(sample_tex[0]));
      sample_fprint[0] = p->tex_fprint;
      vs.set_comps544[0] = 4;
   }
   fs.code = sgxws_upload_usse2(c, false, p->fs_code, 2, 0, &fs.code_fprint);
   CHECK(vs.code && fs.code, "program upload");

   st.depth_func = p->depth_func;
   st.depth_write = true;
   st.cull = SGXWS_BACK;
   st.front_ccw = true;
   st.color_mask = p->color_mask;
   st.vp_scale[0] = p->vp_scale0;
   st.vp_scale[1] = 32.0f;
   st.vp_scale[2] = 0.5f;
   st.vp_translate[0] = 32.0f;
   st.vp_translate[1] = 32.0f;
   st.vp_translate[2] = 0.5f;
   st.clip = (struct sgxws_rect){0, 0, FAKE_TARGET_W, FAKE_TARGET_H};
   st.line_width = 1.0f;

   d.prim = SGXWS_TRIANGLES;
   d.count = 3;
   d.verts = (const uint32_t *)verts;
   d.indices = p->indexed ? p->indices : NULL;
   d.n_indices = p->indexed ? 3 : 0;
   d.vs = &vs;
   d.fs = &fs;
   d.state = &st;
   if (p->sample) {
      d.tex = (const uint32_t(*)[4])sample_tex;
      d.tex_fprint = sample_fprint;
   } else {
      d.tex = (const uint32_t(*)[4])&zero; /* unused: no PDS samples */
   }

   CHECK(sgxws_begin(c, rt, &t) == 0, "begin");
   if (p->clear) {
      const float rgba[4] = {
         (float)(p->clear_argb >> 16 & 0xff) / 255.0f,
         (float)(p->clear_argb >> 8 & 0xff) / 255.0f,
         (float)(p->clear_argb & 0xff) / 255.0f,
         (float)(p->clear_argb >> 24 & 0xff) / 255.0f,
      };

      CHECK(sgxws_clear(c, rgba, 0.5f, true, 0xf, -1) == 0, "clear");
   }
   CHECK(sgxws_draw(c, &d) == 0, "draw");
   CHECK(sgxws_flush(c, 0) == 0, "flush");

   out->hash = c->last_fprint;
   out->n_fprints = c->n_fprints;
   out->kicks = fd.kicks;
   out->waits = fd.waits;
   out->done_seq = sgxws_done_seq(c);
   out->kicks_seq = c->kicks;
   out->wait_rc = sgxws_wait_idle(c, 2000);

   sgxws_rt_destroy(c, rt);
   sgxws_ctx_destroy(c);
}

static void
test_addresses_skipped(void)
{
   struct draw_params p = {0};
   struct run_result a, b;

   params_default(&p);
   run_draw(&p, 0, false, &a);
   run_draw(&p, 1, false, &b);
   CHECK(a.n_fprints == 1, "one job (draw): %u", a.n_fprints);
   CHECK(a.hash == b.hash, "addresses changed the hash: %016llx vs %016llx",
         (unsigned long long)a.hash, (unsigned long long)b.hash);
   printf("ok   addresses skipped (%016llx)\n", (unsigned long long)a.hash);
}

static void
test_shader_word_changes(void)
{
   struct draw_params p = {0}, q;
   struct run_result a, b;

   params_default(&p);
   run_draw(&p, 0, false, &a);
   q = p;
   q.fs_code[0] ^= 1;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "fragment word change did not change hash");
   q = p;
   q.vs_code[0] ^= 1;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "vertex word change did not change hash");
   printf("ok   shader words change the hash\n");
}

static void
test_state_changes(void)
{
   struct draw_params p = {0}, q;
   struct run_result a, b;

   params_default(&p);
   run_draw(&p, 0, false, &a);
   q = p;
   q.vp_scale0 = 16.0f;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "viewport change did not change hash");
   q = p;
   q.depth_func = SGXWS_ALWAYS;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "depth state change did not change hash");
   q = p;
   q.color_mask = 0x7;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "colour mask change did not change hash");
   printf("ok   state fields change the hash\n");
}

static void
test_texture_and_data_changes(void)
{
   struct draw_params p = {0}, q;
   struct run_result a, b;

   params_default(&p);
   run_draw(&p, 0, false, &a);
   q = p;
   q.tex[0] ^= 1; /* T0: format/filter, not the address */
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "texture T0 change did not change hash");
   q = p;
   q.tex[SGX544_TEX_T2_INDEX] ^= 0x100000u; /* T2 is the base address */
   run_draw(&q, 0, false, &b);
   CHECK(a.hash == b.hash, "texture T2 address changed the hash");
   q = p;
   q.vertex_word ^= 1;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "vertex data change did not change hash");
   q = p;
   q.indexed = true;
   run_draw(&q, 0, false, &a);
   q.indices[1] = 2;
   q.indices[2] = 1;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "index data change did not change hash");
   printf("ok   texture words and vertex/index data change the hash\n");
}

static void
test_texture_content(void)
{
   enum { W = 8u, H = 8u };
   struct sgx544_tex_fmt f;
   uint8_t src_a[W * H * 4], src_b[W * H * 4];
   uint8_t dst_a[W * H * 4], dst_b[W * H * 4];
   struct draw_params p = {0}, q;
   struct run_result a, b;
   size_t bytes;

   CHECK(sgx544_tex_format(PIPE_FORMAT_R8G8B8A8_UNORM, &f), "format");
   for (unsigned i = 0; i < sizeof(src_a); i++)
      src_a[i] = (uint8_t)(i * 3 + 1);
   memcpy(src_b, src_a, sizeof(src_a));
   src_b[0] ^= 0xffu; /* one texel byte differs */
   bytes = sgx544_tex_level_bytes(&f, W, H);
   CHECK(bytes <= sizeof(dst_a), "encoded size %zu", bytes);
   memset(dst_a, 0, sizeof(dst_a));
   memset(dst_b, 0, sizeof(dst_b));
   sgx544_tex_encode_box(&f, W, H, dst_a, src_a, W * 4, 0, 0, W, H);
   sgx544_tex_encode_box(&f, W, H, dst_b, src_b, W * 4, 0, 0, W, H);
   CHECK(memcmp(dst_a, dst_b, bytes) != 0, "different texels encoded the same");

   params_default(&p);
   p.sample = true;
   p.sample_tex[0] = 0x1000u;
   p.sample_tex[1] = 0x2000u;
   p.sample_tex[2] = 0x3000u;
   p.sample_tex[3] = 0x4000u;
   p.tex_fprint = sgx_fprint_bytes(sgx_fprint_init(), dst_a, bytes);
   run_draw(&p, 0, false, &a);
   run_draw(&p, 1, false, &b);
   CHECK(a.hash == b.hash, "same texel bytes and words changed the hash with addresses");
   q = p;
   q.tex_fprint = sgx_fprint_bytes(sgx_fprint_init(), dst_b, bytes);
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "different uploaded texel bytes did not change the hash");
   printf("ok   texture content hash changes with uploaded texel bytes\n");
}

static void
test_spill_hash(void)
{
   struct draw_params p = {0}, q;
   struct run_result a, b;

   params_default(&p);
   p.spill = true;
   p.spill_sa = 3;
   p.spill_dwords = 4;
   p.spill_slot = 8;
   p.spill_keys = 1;
   run_draw(&p, 0, false, &a);
   run_draw(&p, 1, false, &b);
   CHECK(a.hash == b.hash, "spill scratch address changed the hash");
   q = p;
   q.spill_slot = 16;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "spill slot size did not change the hash");
   q = p;
   q.spill_dwords = 8;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "spill dwords did not change the hash");
   q = p;
   q.spill_keys = 2;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "spill key count did not change the hash");
   q = p;
   q.spill_sa = 4;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "spill sa register did not change the hash");
   q = p;
   q.fs_code[0] ^= 1;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "spill program words did not change the hash");
   printf("ok   spill form and slot size change the hash, scratch address skipped\n");
}

static void
test_clear(void)
{
   struct draw_params p = {0}, q;
   struct run_result a, b;

   params_default(&p);
   p.clear = true;
   run_draw(&p, 0, false, &a);
   run_draw(&p, 1, false, &b);
   CHECK(a.n_fprints == 2, "clear and draw are two jobs: %u", a.n_fprints);
   CHECK(a.hash == b.hash, "clear+draw addresses changed the hash");
   q = p;
   q.clear_argb ^= 0x100u;
   run_draw(&q, 0, false, &b);
   CHECK(a.hash != b.hash, "clear colour change did not change hash");
   printf("ok   clear job hashes\n");
}

static void
test_nosubmit(void)
{
   struct draw_params p = {0};
   struct run_result real, a;

   params_default(&p);
   run_draw(&p, 0, false, &real);
   run_draw(&p, 0, true, &a);
   CHECK(a.kicks == 0, "nosubmit kicked %u times", a.kicks);
   CHECK(a.waits == 0, "nosubmit waited %u times", a.waits);
   CHECK(a.wait_rc == 0, "wait_idle returned %d", a.wait_rc);
   CHECK(a.done_seq == a.kicks_seq, "done_seq %u, kicks %u", a.done_seq, a.kicks_seq);
   CHECK(a.n_fprints == 1 && a.hash != 0, "nosubmit did not hash the job");
   CHECK(a.hash == real.hash && a.n_fprints == real.n_fprints,
         "nosubmit hash %016llx (%u), real %016llx (%u)",
         (unsigned long long)a.hash, a.n_fprints, (unsigned long long)real.hash,
         real.n_fprints);
   p.clear = true;
   run_draw(&p, 0, false, &real);
   run_draw(&p, 0, true, &a);
   CHECK(a.kicks == 0 && a.waits == 0, "nosubmit clear kicked or waited");
   CHECK(a.hash == real.hash && a.n_fprints == real.n_fprints,
         "nosubmit clear hash differs");
   printf("ok   nosubmit builds and hashes without a kick\n");
}

int
main(void)
{
   test_addresses_skipped();
   test_shader_word_changes();
   test_state_changes();
   test_texture_and_data_changes();
   test_texture_content();
   test_spill_hash();
   test_clear();
   test_nosubmit();
   if (failures)
      printf("%d failed\n", failures);
   else
      printf("all passed\n");
   return failures ? 1 : 0;
}
