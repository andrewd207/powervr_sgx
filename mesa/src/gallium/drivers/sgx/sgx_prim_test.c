/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * sgx_prim: the triangle lists sgx_draw544.c draws. The SGX544 has triangle
 * lists only, so a strip or fan becomes one list's indices on the CPU
 * (sgx_prim_expand): a strip's triangles keep the strip's winding, its odd
 * ones swapping their first two vertices (t+1, t, t+2, sgx_draw.c's order),
 * a fan's triangle t is 0, t+1, t+2.  Strips and fans of three, four and
 * five vertices, and the degenerate two-vertex ones.
 */
#include <stdio.h>
#include <stdint.h>

#include "sgx_prim.h"

static int failures;

/* a generated list, room for the largest draw the tests make */
#define LIST_MAX 16
static uint32_t list[LIST_MAX];

/* the lists the tests expect */
static const uint32_t strip3[] = {0, 1, 2};
static const uint32_t strip4[] = {0, 1, 2, 2, 1, 3};
static const uint32_t strip5[] = {0, 1, 2, 2, 1, 3, 2, 3, 4};
static const uint32_t fan3[] = {0, 1, 2};
static const uint32_t fan4[] = {0, 1, 2, 0, 2, 3};
static const uint32_t fan5[] = {0, 1, 2, 0, 2, 3, 0, 3, 4};

/* A mode's count vertices as a list, against the want list (n_want indices;
 * want is unused when there is no list). */
static void
check(const char *what, enum mesa_prim mode, unsigned count, const uint32_t *want,
       unsigned n_want)
{
   unsigned n = sgx_prim_expand(mode, count, list);

   if (n != n_want) {
      printf("FAIL %s: %u indices, want %u\n", what, n, n_want);
      failures++;
      return;
   }
   for (unsigned i = 0; i < n; i++) {
      if (list[i] != want[i]) {
         printf("FAIL %s: index %u is %u, want %u\n", what, i, list[i], want[i]);
         failures++;
         return;
      }
   }
   printf("ok   %s (%u indices)\n", what, n);
}

int
main(void)
{
   check("a strip of 3", MESA_PRIM_TRIANGLE_STRIP, 3, strip3, 3);
   check("a strip of 4", MESA_PRIM_TRIANGLE_STRIP, 4, strip4, 6);
   check("a strip of 5", MESA_PRIM_TRIANGLE_STRIP, 5, strip5, 9);
   check("a fan of 3", MESA_PRIM_TRIANGLE_FAN, 3, fan3, 3);
   check("a fan of 4", MESA_PRIM_TRIANGLE_FAN, 4, fan4, 6);
   check("a fan of 5", MESA_PRIM_TRIANGLE_FAN, 5, fan5, 9);
   /* fewer than three vertices: no triangles */
   check("a strip of 2", MESA_PRIM_TRIANGLE_STRIP, 2, strip3, 0);
   check("a fan of 2", MESA_PRIM_TRIANGLE_FAN, 2, fan3, 0);
   if (failures)
      printf("%d failed\n", failures);
   else
      printf("all passed\n");
   return failures ? 1 : 0;
}