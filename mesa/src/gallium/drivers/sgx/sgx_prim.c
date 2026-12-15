/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/* The primitives the hardware doesn't have as lists, drawn as lists on the
 * CPU (sgx_draw.c's expanded_count/expanded_vertex, sgx_draw544.c's
 * sgx_prim_expand: a strip or fan as one triangle list's indices). */

#include "sgx_prim.h"

#include "util/u_prim.h"

/* how many vertices the list has (the count already trimmed to whole
 * primitives) */
unsigned
sgx_expanded_count(enum mesa_prim mode, unsigned count)
{
   switch (mode) {
   case MESA_PRIM_TRIANGLE_FAN:
   case MESA_PRIM_POLYGON:
      return (count - 2) * 3;
   case MESA_PRIM_TRIANGLE_STRIP:
      return (count - 2) * 3;
   case MESA_PRIM_LINE_STRIP:
      return 2 * (count - 1);
   case MESA_PRIM_LINE_LOOP:
      return 2 * count;
   case MESA_PRIM_QUADS:
      return count / 4 * 6;
   case MESA_PRIM_QUAD_STRIP:
      return (count / 2 - 1) * 6;
   default:
      return count;
   }
}

/* the list's i-th vertex, as an offset into the draw */
unsigned
sgx_expanded_vertex(enum mesa_prim mode, unsigned i, unsigned out_count)
{
   switch (mode) {
   case MESA_PRIM_TRIANGLE_FAN:
   case MESA_PRIM_POLYGON:
      return i % 3 == 0 ? 0 : i / 3 + i % 3;
   /* a quad's two triangles keep its winding and both end on its last
    * vertex, GL's provoking vertex for quads: 0 1 3, 1 2 3 */
   case MESA_PRIM_QUADS: {
      static const uint8_t quad[6] = {0, 1, 3, 1, 2, 3};
      return i / 6 * 4 + quad[i % 6];
   }
   /* a strip's quad is 2q, 2q+1, 2q+3, 2q+2 around, its last vertex 2q+3:
    * 0 1 3, 2 0 3 */
   case MESA_PRIM_QUAD_STRIP: {
      static const uint8_t quad[6] = {0, 1, 3, 2, 0, 3};
      return i / 6 * 2 + quad[i % 6];
   }
   /* a strip's triangle t is t, t+1, t+2, its odd ones t+1, t, t+2 (GL's
    * order, so every triangle keeps the strip's winding) */
   case MESA_PRIM_TRIANGLE_STRIP: {
      static const uint8_t odd[3] = {1, 0, 2};
      return i / 3 + (i / 3 & 1 ? odd[i % 3] : i % 3);
   }
   case MESA_PRIM_LINE_STRIP:
      return (i + 1) / 2;
   case MESA_PRIM_LINE_LOOP:
      return i == out_count - 1 ? 0 : (i + 1) / 2;
   default:
      return i;
   }
}

/* A triangle strip's or fan's draw as one triangle list's indices: the n
 * indices, each a vertex of the draw's own count, 0 when the draw has
 * fewer than three vertices (u_trim_pipe_prim's minimum). */
unsigned
sgx_prim_expand(enum mesa_prim mode, unsigned count, uint32_t *out)
{
   unsigned n;

   if (!u_trim_pipe_prim(mode, &count))
      return 0;
   n = sgx_expanded_count(mode, count);
   for (unsigned i = 0; i < n; i++)
      out[i] = sgx_expanded_vertex(mode, i, n);
   return n;
}