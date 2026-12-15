/*
 * Copyright © 2026 Joseph Telaak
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
#include "util/u_math.h"
#include "util/u_prim.h"

#include "sgx_context.h"
#include "sgx_prim.h"
#include "sgx_program.h"
#include "sgx_resource.h"
#include "sgx_screen.h"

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

static void
draw_one(struct sgx_context *ctx, const struct pipe_draw_info *info,
         const struct pipe_draw_start_count_bias *dr)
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
      };

      sgx_draw_build_state(ctx, &st);
      if (sgxws_draw(ctx->hw, &d))
         SGX_DBG(DRAW, "SGX544: the draw wasn't recorded\n");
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
          const struct pipe_draw_start_count_bias *dr)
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
   draw_one(ctx, &list_info, &list_dr);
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
   if (!ctx->vs || !ctx->fs || ctx->vs->kind != SGX_SHADER_COMPILED ||
       ctx->fs->kind != SGX_SHADER_COMPILED || !ctx->vs->prog.code || !ctx->fs->prog.code) {
      SGX_DBG(DRAW, "SGX544: a draw without both programs compiled for USSE2: not drawn\n");
      return;
   }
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
   if (!sgx_usse2_specialize(ctx, ctx->vs) || !sgx_usse2_specialize(ctx, ctx->fs)) {
      SGX_DBG(DRAW, "SGX544: a program could not be made for this draw's values: not "
                    "drawn\n");
      return;
   }
   for (unsigned i = 0; i < num_draws; i++) {
      if (info->mode == MESA_PRIM_TRIANGLE_STRIP || info->mode == MESA_PRIM_TRIANGLE_FAN)
         draw_prim(ctx, info, &draws[i]);
      else
         draw_one(ctx, info, &draws[i]);
   }
}
