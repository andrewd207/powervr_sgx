/*
 * Copyright © 2026 servidorjarvis1-svg
 * SPDX-License-Identifier: MIT
 */

/*
 * A vertex program with a divergent integer loop runs through the driver's
 * real lowering and compiler (no GPU).  On USSE2 the vertex task has no
 * group slots, so the loop must keep its plain break: a quad_vote_any
 * intrinsic would fail to compile (the USSE2 backend has no form for it).
 * The driver's compile_shader_ints() sets the options and runs the passes;
 * this test calls the same entry point.
 */
#include "compiler/glsl_types.h"
#include "gallium/drivers/sgx/sgx_context.h"
#include "gallium/drivers/sgx/sgx_program.h"
#include "gallium/drivers/sgx/sgx_screen.h"
#include "nir.h"
#include "nir_builder.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "sgx_core.h"

#include <stdio.h>
#include <string.h>

static struct sgx_screen screen;
static struct sgx_core core;
static struct sgx_context ctx;
static struct sgx_pipe_shader so;

static void
init(void)
{
   memset(&screen, 0, sizeof(screen));
   memset(&core, 0, sizeof(core));
   memset(&ctx, 0, sizeof(ctx));
   memset(&so, 0, sizeof(so));
   core.usse = SGX_USSE2;
   screen.core = &core;
   /* the driver compiles native integers when the stage's caps say so */
   ((struct pipe_shader_caps *)screen.base.shader_caps)[MESA_SHADER_VERTEX]
      .integers = 1;
   ctx.base.screen = &screen.base;
}

/* the dEQP for_dynamic_iterations shape: the loop bound comes from an
 * attribute, so its break is divergent and it has no static bound */
static struct nir_shader *
make_loop_shader(unsigned trips)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, sgx_get_nir_options(false), "native_loop");
   nir_variable *a_pos = nir_variable_create(
      b.shader, nir_var_shader_in, glsl_vec4_type(), "a_position");
   nir_variable *a_coords = nir_variable_create(
      b.shader, nir_var_shader_in, glsl_vec4_type(), "a_coords");
   nir_variable *a_one = nir_variable_create(
      b.shader, nir_var_shader_in, glsl_float_type(), "a_one");
   nir_variable *pos = nir_variable_create(
      b.shader, nir_var_shader_out, glsl_vec4_type(), "gl_Position");
   nir_variable *col = nir_variable_create(
      b.shader, nir_var_shader_out, glsl_vec_type(3), "v_color");
   nir_variable *res;
   nir_variable *ndx;

   a_pos->data.location = VERT_ATTRIB_GENERIC0;
   a_pos->data.driver_location = 0;
   a_coords->data.location = VERT_ATTRIB_GENERIC1;
   a_coords->data.driver_location = 1;
   a_one->data.location = VERT_ATTRIB_GENERIC2;
   a_one->data.driver_location = 2;
   a_one->data.precision = GLSL_PRECISION_MEDIUM;
   pos->data.location = VARYING_SLOT_POS;
   col->data.location = VARYING_SLOT_VAR0;
   col->data.precision = GLSL_PRECISION_MEDIUM;

   nir_store_var(&b, pos, nir_load_var(&b, a_pos), 0xf);
   nir_def *one = nir_f2i32(&b, nir_fadd_imm(&b, nir_load_var(&b, a_one), 0.5f));
   nir_def *bound = nir_imul(&b, one, nir_imm_int(&b, trips));

   res = nir_local_variable_create(b.impl, glsl_vec4_type(), "res");
   ndx = nir_local_variable_create(b.impl, glsl_int_type(), "ndx");
   nir_store_var(&b, res, nir_load_var(&b, a_coords), 0xf);
   nir_store_var(&b, ndx, nir_imm_int(&b, 0), 1);
   nir_push_loop(&b);
   nir_def *i = nir_load_var(&b, ndx);
   nir_push_if(&b, nir_ige(&b, i, bound));
   nir_jump(&b, nir_jump_break);
   nir_pop_if(&b, NULL);
   nir_def *r = nir_load_var(&b, res);
   nir_store_var(&b, res, nir_swizzle(&b, r, (unsigned[]){1, 2, 3, 0}, 4), 0xf);
   nir_store_var(&b, ndx, nir_iadd_imm(&b, i, 1), 1);
   nir_pop_loop(&b, NULL);
   nir_store_var(&b, col, nir_trim_vector(&b, nir_load_var(&b, res), 3), 0x7);
   return b.shader;
}

/* the dEQP 101_iterations shape: a constant-bounded vertex loop */
static struct nir_shader *
make_constant_loop_shader(unsigned trips)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, sgx_get_nir_options(false), "native_constant_loop");
   nir_variable *a_pos = nir_variable_create(
      b.shader, nir_var_shader_in, glsl_vec4_type(), "a_position");
   nir_variable *a_coords = nir_variable_create(
      b.shader, nir_var_shader_in, glsl_vec4_type(), "a_coords");
   nir_variable *pos = nir_variable_create(
      b.shader, nir_var_shader_out, glsl_vec4_type(), "gl_Position");
   nir_variable *col = nir_variable_create(
      b.shader, nir_var_shader_out, glsl_vec_type(3), "v_color");
   nir_variable *res;
   nir_variable *ndx;

   a_pos->data.location = VERT_ATTRIB_GENERIC0;
   a_pos->data.driver_location = 0;
   a_coords->data.location = VERT_ATTRIB_GENERIC1;
   a_coords->data.driver_location = 1;
   pos->data.location = VARYING_SLOT_POS;
   col->data.location = VARYING_SLOT_VAR0;
   col->data.precision = GLSL_PRECISION_MEDIUM;

   nir_store_var(&b, pos, nir_load_var(&b, a_pos), 0xf);
   res = nir_local_variable_create(b.impl, glsl_vec4_type(), "res");
   ndx = nir_local_variable_create(b.impl, glsl_int_type(), "ndx");
   nir_store_var(&b, res, nir_load_var(&b, a_coords), 0xf);
   nir_store_var(&b, ndx, nir_imm_int(&b, 0), 1);
   nir_push_loop(&b);
   nir_def *i = nir_load_var(&b, ndx);
   nir_push_if(&b, nir_ige(&b, i, nir_imm_int(&b, trips)));
   nir_jump(&b, nir_jump_break);
   nir_pop_if(&b, NULL);
   nir_def *r = nir_load_var(&b, res);
   nir_store_var(&b, res, nir_swizzle(&b, r, (unsigned[]){1, 2, 3, 0}, 4), 0xf);
   nir_store_var(&b, ndx, nir_iadd_imm(&b, i, 1), 1);
   nir_pop_loop(&b, NULL);
   nir_store_var(&b, col, nir_trim_vector(&b, nir_load_var(&b, res), 3), 0x7);
   return b.shader;
}

int
main(void)
{
   struct nir_shader *nir;
   int fails = 0;

   glsl_type_singleton_init_or_ref();
   init();

   nir = make_loop_shader(3);
   if (!sgx_program_compile_nir(&ctx, &so, nir)) {
      fprintf(stderr, "FAIL: native integer vertex loop did not compile\n");
      fails++;
   } else {
      printf("  native integer vertex loop: compiled through the driver pipeline\n");
   }
   ralloc_free(nir);

   nir = make_loop_shader(101);
   if (!sgx_program_compile_nir(&ctx, &so, nir)) {
      fprintf(stderr, "FAIL: 101-iteration dynamic vertex loop did not compile\n");
      fails++;
   } else {
      printf("  101-iteration dynamic vertex loop: compiled through the driver pipeline\n");
   }
   ralloc_free(nir);

   nir = make_constant_loop_shader(101);
   if (!sgx_program_compile_nir(&ctx, &so, nir)) {
      fprintf(stderr, "FAIL: 101-iteration constant vertex loop did not compile\n");
      fails++;
   } else {
      printf("  101-iteration constant vertex loop: compiled through the driver pipeline\n");
   }
   ralloc_free(nir);
   free(so.vary);

   if (fails)
      fprintf(stderr, "%d check(s) failed\n", fails);
   else
      printf("sgx_native_loops: all checks passed\n");
   glsl_type_singleton_decref();
   return fails != 0;
}
