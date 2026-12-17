/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/*
 * Draws on a USSE2 core (the SGX544): the vertex and fragment programs
 * are the compiler's USSE2 output (compile_shader), run by the TA and the
 * 3D on the GPU (sgx_frame544_rec.c). The draw gathers each vertex's
 * attributes, a vec4 each in the vertex shader's input order, from the
 * buffers in CPU memory and hands them, with 16-bit indices, to the
 * winsys. Triangle lists; triangle strips and fans become one list's
 * indices here, on the CPU (sgx_prim.c), so each is still one draw.
 */

#include "util/format/u_format.h"
#include "util/u_debug.h"
#include "util/u_dump.h"
#include "util/u_math.h"
#include "util/u_prim.h"

#include "sgx_context.h"
#include "sgx_fprint.h"
#include "sgx_prim.h"
#include "sgx_program.h"
#include "sgx_resource.h"
#include "sgx_screen.h"
#include "sgx_tex544.h"
#include "sgx_texture.h"

#define VEC4_DWORDS 4u

static const void *
buffer_data(const struct pipe_vertex_buffer *vb)
{
   if (vb->is_user_buffer)
      return vb->buffer.user;
   return vb->buffer.resource ? sgx_resource(vb->buffer.resource)->data : NULL;
}

/* attribute k of vertex v as a vec4 (0, 0, 0, 1 for a missing element) */
static void
fetch(const struct sgx_context *ctx, unsigned k, unsigned v, float out[VEC4_DWORDS])
{
   const struct pipe_vertex_element *ve;
   const uint8_t *base;

   out[0] = out[1] = out[2] = 0.0f;
   out[3] = 1.0f;
   if (!ctx->velems || k >= ctx->velems->num_elements)
      return;
   ve = &ctx->velems->elements[k];
   if (ve->vertex_buffer_index >= ctx->num_vertex_buffers)
      return;
   base = buffer_data(&ctx->vertex_buffers[ve->vertex_buffer_index]);
   if (!base)
      return;
   base += ctx->vertex_buffers[ve->vertex_buffer_index].buffer_offset + ve->src_offset +
           (ve->instance_divisor ? 0 : (size_t)v * ve->src_stride);
   util_format_unpack_rgba(ve->src_format, out, base, 1);
}

static unsigned
index_at(const struct pipe_draw_info *info, const void *idx, unsigned i)
{
   switch (info->index_size) {
   case 1:
      return ((const uint8_t *)idx)[i];
   case 2:
      return ((const uint16_t *)idx)[i];
   default:
      return ((const uint32_t *)idx)[i];
   }
}

/* A texture the GPU renders into, sampled where it lies (sgx_tex544.h, T1 layout 3 or 6): its
 * memory is linear rows in the CPU-visible layout, uploads and renders both write it, so one copy
 * serves both and no twiddled shadow is made. Only a plain 2D level 0 of a format whose texel is
 * stored as it is sampled: a mipmapped or cube one is twiddled (the end-of-tile task renders
 * neither), an X format needs its alpha forced (which the shadow does), and a view of a higher
 * level has no linear walk. */
static bool
rt_sampled_in_place(const struct pipe_sampler_view *view, const struct pipe_sampler_state *ss,
                    const struct sgx544_tex_fmt *f)
{
   const struct pipe_resource *p = view->texture;
   const struct sgx_resource *res = sgx_resource(view->texture);

   /* SGX_RT_NO_INPLACE: the twiddled copy instead, to compare the two (a probe) */
   /* Only what the hardware has been shown to read: NEAREST taps with CLAMP wrap (rtsample, the
    * dependent reads). A linear tap or a repeat or mirror wrap of linear rows is unchecked, and a
    * tap past the rows reset the GPU in the FBO tests; those go through the twiddled copy.
    * SGX_RT_INPLACE_ANY=1 lifts it, to confirm one (a probe). */
   if (!debug_get_bool_option("SGX_RT_INPLACE_ANY", false) &&
       (ss->min_img_filter != PIPE_TEX_FILTER_NEAREST || ss->mag_img_filter != PIPE_TEX_FILTER_NEAREST ||
        (ss->wrap_s != PIPE_TEX_WRAP_CLAMP_TO_EDGE && ss->wrap_s != PIPE_TEX_WRAP_CLAMP) ||
        (ss->wrap_t != PIPE_TEX_WRAP_CLAMP_TO_EDGE && ss->wrap_t != PIPE_TEX_WRAP_CLAMP)))
      return false;
   if (debug_get_bool_option("SGX_RT_NO_INPLACE", false))
      return false;
   return p->target == PIPE_TEXTURE_2D && p->array_size == 1 && p->nr_samples <= 1 &&
          (p->bind & PIPE_BIND_RENDER_TARGET) &&
          !(p->bind & (PIPE_BIND_DISPLAY_TARGET | PIPE_BIND_SCANOUT | PIPE_BIND_SHARED)) &&
          !p->last_level && !view->u.tex.first_level && res->texture && res->bo.va &&
          !f->etc1 && !f->force_alpha && f->unit_bytes == sgx_tex_bpp(p->format) &&
          !sgx_tex_twiddled(p, p->width0, p->height0);
}

/* SGX_DEBUG=fprint: the content hash of the copy of unit's texture the
 * SGX544 samples (or a marker when the GPU or another device wrote it).
 * Called after sgx544_unit_words has made the cube0 or shadow copy. */
static uint64_t
sgx544_unit_fprint(struct sgx_context *ctx, unsigned unit)
{
   const struct pipe_sampler_view *view =
      unit < PIPE_MAX_SHADER_SAMPLER_VIEWS ? ctx->views[unit] : NULL;
   const struct pipe_sampler_state *ss = unit < PIPE_MAX_SAMPLERS ? ctx->samplers[unit] : NULL;
   struct sgx_resource *res;

   if (!view || !view->texture || !ss)
      return 0;
   res = sgx_resource(view->texture);
   if (res->shared || res->wrapped)
      return SGX_FPRINT_TEX_IMPORTED;
   if (res->targeted || (view->texture->bind & PIPE_BIND_RENDER_TARGET))
      return SGX_FPRINT_TEX_GPU_WRITTEN;
   if (view->target == PIPE_TEXTURE_CUBE && view->texture->last_level &&
       ss->min_mip_filter == PIPE_TEX_MIPFILTER_NONE)
      return res->cube0_fprint;
   if (sgx_tex544_layout(view->texture))
      return res->content_fprint;
   return SGX_FPRINT_TEX_GPU_WRITTEN;
}

/* The words of the texture and sampler bound to unit `unit` (sgx_tex544.h), or false, with the
 * reason in *whyp, when the unit's texture is not one the SGX544 samples. */
bool
sgx544_unit_words(struct sgx_context *ctx, unsigned unit, uint32_t tex[SGX544_TEX_WORDS],
                  const char **whyp)
{
   const struct pipe_sampler_view *view = unit < PIPE_MAX_SHADER_SAMPLER_VIEWS ? ctx->views[unit] : NULL;
   const struct pipe_sampler_state *ss = unit < PIPE_MAX_SAMPLERS ? ctx->samplers[unit] : NULL;
   const char *why = NULL;
   struct sgx_resource *res = NULL;
   struct sgx544_tex_fmt f;
   uint32_t va = 0;
   unsigned was_rendered = 0; /* the levels the GPU rendered, before the CPU copy caught up */

   if (!view || !view->texture || !ss) {
      why = "no texture or sampler is bound";
   } else if ((view->target != PIPE_TEXTURE_2D && view->target != PIPE_TEXTURE_CUBE) ||
              view->target != view->texture->target ||
              (!sgx_tex544_layout(view->texture) && !sgx_tex544_shadowed(view->texture))) {
      if (!ctx->warned_prim)
         fprintf(stderr, "sgx: SGX544: texture unit %u: view target %s, texture target %s, format %s, bind %#x\n",
              unit, util_str_tex_target(view->target, true),
              util_str_tex_target(view->texture->target, true),
              util_format_short_name(view->texture->format), view->texture->bind);
      why = "it is not a 2D texture or cube map of a format the SGX544 samples";
   } else if (!sgx544_tex_format(view->texture->format, &f)) {
      why = "its format has no texture word";
   } else if (view->target == PIPE_TEXTURE_CUBE && view->u.tex.first_level) {
      /* the faces' stride is the chain's from level 0 (T2 is face 0's base) */
      why = "a cube view that starts above level 0 has no texture word";
   } else {
      res = sgx_resource(view->texture);
      if (rt_sampled_in_place(view, ss, &f)) {
         unsigned w = view->texture->width0, h = view->texture->height0;
         unsigned pitch = sgx_tex_row_pitch(view->texture, w, h);
         /* SGX_RT_SAMPLE_LAYOUT names a layout to try instead (0, 3, 6: sgx_tri544 rtsample's
          * control and probes) */
         int layout = debug_get_num_option("SGX_RT_SAMPLE_LAYOUT", SGX544_LAYOUT_OVERRIDE_OFF);

         static bool said;

         if (layout != SGX544_LAYOUT_OVERRIDE_OFF && !said) {
            /* the override is a test's control: say once that it took effect */
            fprintf(stderr, "sgx: SGX544: textures that are render targets are sampled in place with layout %d "
                            "(SGX_RT_SAMPLE_LAYOUT)\n", layout);
            said = true;
         }
         if (layout == SGX544_LAYOUT_OVERRIDE_OFF)
            layout =pitch == align(w, SGX544_LINEAR_PITCH_ROUND_TEXELS) ? SGX544_T1_LAYOUT_VAL_LINEAR
                                                                           : SGX544_T1_LAYOUT_VAL_STRIDED;
         /* a render of it still being recorded is kicked first: the draw reads what it wrote */
         sgx_flush_resource_writes(ctx, res);
         if (!sgx544_tex_words(view, ss, res->bo.va + sgx_tex_offset(view->texture, 0, 0), tex)) {
            why = "its size or wrap mode has no texture word";
         } else {
            sgx544_tex_set_layout(tex, (unsigned)layout, pitch);
            SGX_DBG(DRAW, "SGX544: unit %u samples a texture in place (rows as rendered): layout %d, pitch %u, "
                          "T0 %08x T1 %08x T2 %08x T3 %08x\n",
                    unit, layout, pitch, tex[0], tex[1], tex[2], tex[3]);
            *whyp = NULL;
            return true;
         }
      } else if (view->target == PIPE_TEXTURE_CUBE && view->texture->last_level &&
                 ss->min_mip_filter == PIPE_TEX_MIPFILTER_NONE) {
         /* the sampler spaces the faces by level 0 alone */
         va = sgx_tex544_cube0(res, &why);
      } else if (sgx_tex544_layout(view->texture))
         va = res->texture ? res->bo.va : 0;
      else {
         /* a texture the GPU rendered into and the sampler does not read in place: the CPU copy
          * catches up first (as for a map), and the twiddled copy is made from it */
         was_rendered = res->rendered;
         if (res->rendered) {
            sgx_flush_resource_writes(ctx, res);
            if (sgxws_bo_wait(&res->bo, 2000))
               fprintf(stderr, "sgx: a render into a sampled texture did not finish\n");
            u_foreach_bit (l, res->rendered)
               sgx_tex_decode_level(res, l);
            res->rendered = 0;
            res->write_gen544++;
         }
         va = sgx_tex544_shadow(res, &why);
      }
      SGX_DBG(DRAW, "SGX544: unit %u samples a texture through its %s%s (target bit %u, levels rendered before the catch-up %#x), format %s %ux%u\n",
              unit, res->texture ? "twiddled copy" : "own storage", va ? "" : " (none made)",
              !!(view->texture->bind & PIPE_BIND_RENDER_TARGET), was_rendered,
              util_format_short_name(view->texture->format), view->texture->width0, view->texture->height0);
      if (!va && !why)
         why = "it has no device copy";
      else if (va && !sgx544_tex_words(view, ss,
                                       va + sgx544_tex_level_offset(&f, view->texture->width0,
                                                                    view->texture->height0,
                                                                    view->u.tex.first_level),
                                       tex))
         why = "its size or wrap mode has no texture word";
   }
   *whyp = why;
   return !why;
}

/* The words of the textures the fragment program samples, sample k's in tex[k]
 * (sgx_tex544.h): false, saying why once, when a unit's texture is not one the
 * SGX544 samples. */
static bool
sample_words(struct sgx_context *ctx, const struct sgx_pipe_shader *fs,
             uint32_t tex[SGXWS_544_SAMPLES_MAX][SGX544_TEX_WORDS],
             uint64_t fprint[SGXWS_544_SAMPLES_MAX])
{
   for (unsigned k = 0; k < fs->prog.n_sample544; k++) {
      unsigned unit = fs->prog.sample544[k].unit;
      const char *why;

      if (!sgx544_unit_words(ctx, unit, tex[k], &why)) {
         if (!ctx->warned_prim)
            fprintf(stderr, "sgx: SGX544: texture unit %u: %s: not drawn\n", unit, why);
         ctx->warned_prim = true;
         return false;
      }
      fprint[k] = sgx544_unit_fprint(ctx, unit);
   }
   return true;
}

static void
draw_one(struct sgx_context *ctx, const struct pipe_draw_info *info,
         const struct pipe_draw_start_count_bias *dr,
         const uint32_t (*tex)[SGX544_TEX_WORDS],
         const uint64_t *tex_fprint, const uint64_t *sa_fprint)
{
   struct sgx_screen *screen = sgx_screen(ctx->base.screen);
   const struct sgx_pipe_shader *vs = ctx->vs, *fs = ctx->fs;
   unsigned attrs = vs->prog.attr_dwords / VEC4_DWORDS, first = dr->start, n_verts;
   const void *idx = NULL;
   uint16_t *indices = NULL;
   float *verts;

   if (dr->count < 3)
      return;
   if (info->index_size) {
      unsigned lo = ~0u, hi = 0;

      idx = info->has_user_indices ? info->index.user
                                   : sgx_resource(info->index.resource)->data;
      if (!idx)
         return;
      idx = (const uint8_t *)idx + (size_t)dr->start * info->index_size;
      for (unsigned i = 0; i < dr->count; i++) {
         unsigned x = index_at(info, idx, i) + dr->index_bias;

         lo = MIN2(lo, x);
         hi = MAX2(hi, x);
      }
      first = lo;
      n_verts = hi - lo + 1;
   } else {
      n_verts = dr->count;
   }
   if (n_verts > SGXWS_MAX_INDICES || dr->count > SGXWS_MAX_INDICES) {
      SGX_DBG(DRAW, "SGX544: a draw of %u vertices, %u indices: not drawn\n", n_verts,
              dr->count);
      return;
   }
   verts = malloc((size_t)n_verts * attrs * VEC4_DWORDS * sizeof(float));
   if (info->index_size)
      indices = malloc(dr->count * sizeof(*indices));
   if (!verts || (info->index_size && !indices))
      goto out;
   for (unsigned v = 0; v < n_verts; v++)
      for (unsigned k = 0; k < attrs; k++)
         fetch(ctx, k, first + v, verts + (v * attrs + k) * VEC4_DWORDS);
   for (unsigned i = 0; indices && i < dr->count; i++)
      indices[i] = index_at(info, idx, i) + dr->index_bias - first;

   simple_mtx_lock(&screen->lock);
   if (sgx_draw_begin_frame(ctx)) {
      SGX_DBG(DRAW, "SGX544: the draw's pixel program declares %u temporaries and %u pa registers (the window's units are made from these, plus the probes' extras); n_sa %u from sa%u\n",
              fs->prog.temps, MAX2(fs->prog.pa544, fs->prog.pa_dwords), fs->prog.n_sa544, fs->prog.sa544_base);
      struct sgxws_state st;
      struct sgxws_draw d = {
         .prim = SGXWS_TRIANGLES,
         .count = n_verts,
         .verts = (const uint32_t *)verts,
         .indices = indices,
         .n_indices = indices ? dr->count : 0,
         .vs = &vs->prog,
         .fs = &fs->prog,
         /* the depth state (sgx_frame544_rec.c) */
         .state = &st,
         .tex = tex,
         .tex_fprint = tex_fprint,
         .sa_fprint = sa_fprint,
      };

      sgx_draw_build_state(ctx, &st);
      struct sgx2_blend blend;

      if (sgx544_blend_options(ctx, &blend) && blend.enable)
         st.pass_type = SGXWS_PASS_TYPE_VAL_TRANSLUCENT;
      if (sgxws_draw(ctx->hw, &d))
         SGX_DBG(DRAW, "SGX544: the draw wasn't recorded\n");
      else
         for (unsigned k = 0; k < fs->prog.n_sample544; k++)
            sgx_resource(ctx->views[fs->prog.sample544[k].unit]->texture)->use_seq =
               sgxws_next_seq(ctx->hw);
   }
   simple_mtx_unlock(&screen->lock);
out:
   free(verts);
   free(indices);
}

/* A triangle strip's or fan's draw as a triangle list's draw: one list of
 * indices (sgx_prim_expand), each entry resolved to the draw's own vertex,
 * so the whole strip or fan is one draw and the list path above draws it. */
static void
draw_prim(struct sgx_context *ctx, const struct pipe_draw_info *info,
          const struct pipe_draw_start_count_bias *dr,
          const uint32_t (*tex)[SGX544_TEX_WORDS],
          const uint64_t *tex_fprint, const uint64_t *sa_fprint)
{
   struct pipe_draw_info list_info;
   struct pipe_draw_start_count_bias list_dr;
   unsigned n_list;
   uint32_t *pos, *verts;

   if (dr->count < 3)
      return; /* a degenerate strip or fan: no triangles */
   /* the list's indices, a whole strip or fan in one: (count - 2) * 3 */
   pos = malloc((size_t)sgx_expanded_count(info->mode, dr->count) * sizeof(*pos));
   if (!pos)
      return;
   n_list = sgx_prim_expand(info->mode, dr->count, pos);
   verts = malloc((size_t)dr->count * sizeof(*verts));
   if (!verts)
      goto out;
   if (info->index_size) {
      const void *idx = info->has_user_indices ? info->index.user
                                               : sgx_resource(info->index.resource)->data;

      if (!idx)
         goto out;
      idx = (const uint8_t *)idx + (size_t)dr->start * info->index_size;
      for (unsigned i = 0; i < dr->count; i++)
         verts[i] = index_at(info, idx, i) + dr->index_bias;
   } else {
      for (unsigned i = 0; i < dr->count; i++)
         verts[i] = dr->start + i;
   }
   for (unsigned i = 0; i < n_list; i++)
      pos[i] = verts[pos[i]];

   list_info = *info;
   list_info.mode = MESA_PRIM_TRIANGLES;
   list_info.index_size = sizeof(*pos);
   list_info.has_user_indices = true;
   list_info.index.user = pos;
   list_dr = *dr;
   list_dr.start = 0;
   list_dr.count = n_list;
   list_dr.index_bias = 0;
   draw_one(ctx, &list_info, &list_dr, tex, tex_fprint, sa_fprint);
out:
   free(pos);
   free(verts);
}

void
sgx_draw544_vbo(struct sgx_context *ctx, const struct pipe_draw_info *info,
                unsigned drawid_offset, const struct pipe_draw_indirect_info *indirect,
                const struct pipe_draw_start_count_bias *draws, unsigned num_draws)
{
   (void)drawid_offset;
   /* (a program that failed for this draw's values or textures keeps its key, and is made again
    * below when they change: sgx_usse2_specialize) */
   if (!ctx->vs || !ctx->fs || (ctx->vs->kind != SGX_SHADER_COMPILED && !ctx->vs->spec.key) ||
       (ctx->fs->kind != SGX_SHADER_COMPILED && !ctx->fs->spec.key)) {
      SGX_DBG(DRAW, "SGX544: a draw without both programs compiled for USSE2: not drawn\n");
      return;
   }
   uint32_t tex[SGXWS_544_SAMPLES_MAX][SGX544_TEX_WORDS];
   uint64_t tex_fprint[SGXWS_544_SAMPLES_MAX] = {0};
   uint64_t sa_fprint[SGXWS_544_SA_READS_MAX] = {0};

   if (indirect || info->instance_count != 1 ||
       (info->mode != MESA_PRIM_TRIANGLES && info->mode != MESA_PRIM_TRIANGLE_STRIP &&
        info->mode != MESA_PRIM_TRIANGLE_FAN)) {
      if (!ctx->warned_prim)
         fprintf(stderr, "sgx: SGX544: only single-instance triangle lists are drawn yet "
                         "(%s)\n", u_prim_name(info->mode));
      ctx->warned_prim = true;
      return;
   }
   /* both faces culled: no triangle is drawn, and the hardware is not asked
    * (sgx544-a31.md round 36) */
   if (ctx->rasterizer && ctx->rasterizer->base.cull_face == PIPE_FACE_FRONT_AND_BACK)
      return;
   /* the programs, made for this draw's uniform values (the draws have no
    * SA load: per-value immediates): sgx_usse2_specialize. The vertex
    * program hands the TA clip coordinates; the TA's viewport group maps
    * them (sgx544-a31.md round 36) */
   if (!sgx_usse2_specialize(ctx, ctx->fs) || !sgx_usse2_specialize(ctx, ctx->vs)) {
      SGX_DBG(DRAW, "SGX544: a program could not be made for this draw's values: not "
                    "drawn\n");
      return;
   }
   if (ctx->fs->prog.n_sample544 && !sample_words(ctx, ctx->fs, tex, tex_fprint))
      return;
   {
      unsigned n_reads = ctx->fs->prog.n_sa544 / SGXWS_544_SA_READ_WORDS;

      for (unsigned j = 0; j < n_reads && j < SGXWS_544_SA_READS_MAX; j++)
         sa_fprint[j] = sgx544_unit_fprint(ctx, ctx->fs->prog.sa544_unit[j]);
   }
   for (unsigned i = 0; i < num_draws; i++) {
      if (info->mode == MESA_PRIM_TRIANGLE_STRIP || info->mode == MESA_PRIM_TRIANGLE_FAN)
         draw_prim(ctx, info, &draws[i], tex, tex_fprint, sa_fprint);
      else
         draw_one(ctx, info, &draws[i], tex, tex_fprint, sa_fprint);
   }
}
