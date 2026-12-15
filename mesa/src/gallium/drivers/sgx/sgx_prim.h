/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

#ifndef SGX_PRIM_H
#define SGX_PRIM_H

#include <stdint.h>

#include "compiler/shader_enums.h"

/* The primitives the hardware doesn't have as lists (fans, quads, quad
 * strips, polygons, line strips and loops), drawn as lists here on the CPU:
 * how many indices a draw's list has (the count already trimmed to whole
 * primitives, u_trim_pipe_prim), and the list's i-th vertex as an offset
 * into the draw.  A strip's odd triangles swap their first two vertices, so
 * every triangle keeps the strip's winding; a fan's triangle t is 0, t+1,
 * t+2. */
unsigned sgx_expanded_count(enum mesa_prim mode, unsigned count);
unsigned sgx_expanded_vertex(enum mesa_prim mode, unsigned i, unsigned out_count);

/* A triangle strip's or fan's draw as one triangle list's indices: the n
 * indices of one list, each entry a vertex of the draw's own count (0 to
 * count - 1), the draw's indices and vertex buffers then applied to them
 * (sgx_draw544.c).  n is 0 when there are fewer than count's three
 * vertices, so a degenerate strip or fan is skipped. */
unsigned sgx_prim_expand(enum mesa_prim mode, unsigned count, uint32_t *out);

#endif