/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

#ifndef SGX_PROGRAM_H
#define SGX_PROGRAM_H

#include <stdbool.h>
#include <stdint.h>

struct nir_builder;
struct nir_tex_instr;
struct nir_shader;
struct nir_shader_compiler_options;
struct sgx_context;
struct sgx_pipe_shader;
struct sgxws_blend;
struct sgx2_blend;

const struct nir_shader_compiler_options *sgx_get_nir_options(bool host_tiled);
uint32_t sgx_fs_program(struct sgx_context *ctx, struct sgx_pipe_shader *so,
                        const struct sgxws_blend *b, bool ms4, uint32_t *doutu1);

/* Lower and compile a stage's NIR with the driver's passes and compiler
 * options, without uploading the program (for host tests: the same code path
 * as a real compile).  False and a log on failure. */
bool sgx_program_compile_nir(struct sgx_context *ctx, struct sgx_pipe_shader *so,
                             struct nir_shader *orig);

/* the NPOT-cube atlas pass, exposed for the native plane-order test */
bool sgx_lower_npot_cube(struct nir_builder *b, struct nir_tex_instr *tex, void *data);

/* the compiled vertex shader vs as it goes with the compiled fragment shader
 * fs (or NULL) and inputs in vtx_fmt (or NULL, f32 x 4): itself when their
 * varyings' sets agree and the inputs are f32 x 4, else a variant writing
 * fs's sets (gl_PointCoord's set 0 included) and unpacking vtx_fmt; NULL if
 * it can't.  For points it keeps the point size st's program writes, which
 * every other draw goes without.  poly_off: a variant adding the polygon
 * offset's constant term, z += units*r*w (lower_poly_offset) */
/* gl_Color, gl_SecondaryColor, their back colours and gl_FogFragCoord */
#define SGX_BUILTIN_VARYING_SLOTS 5u

struct sgx_pipe_shader *sgx_vs_for(struct sgx_context *ctx,
                                   struct sgx_pipe_shader *vs,
                                   const struct sgx_pipe_shader *fs,
                                   const uint8_t *vtx_fmt, bool points,
                                    bool clip_halfz, bool poly_off);

/* SGX_VS_PROBE=1 or 2: the vertex programs' memory probe, its buffer made and, at the context's end,
 * checked and printed */
void sgx_vs_probe_init(struct sgx_context *ctx);
void sgx_vs_probe_fini(struct sgx_context *ctx);

/* whether a USSE2 pixel program may discard (SGX_DISCARD) */
bool sgx_usse2_discard_on(void);

/* whether the draw with pixel program so reads unit's texture, a rendered depth one, where it was rendered:
 * ctx->inplace[unit] and its address (sgx_resource_depth_inplace). Its render is submitted */
bool sgx_depth_unit_inplace(struct sgx_context *ctx, struct sgx_pipe_shader *so, unsigned unit);

/* the texture units a shader, of either stage, samples (all, when it isn't known) */
uint32_t sgx_fs_textures_used(const struct sgx_pipe_shader *fs);
/* the units a shader only queries (textureSize): no TPU read */
uint32_t sgx_shader_query_units(const struct sgx_pipe_shader *so);

/* the bound fragment shader as the draw samples its textures: itself, or a
 * variant decoding the sRGB views it samples (for lines, one without its
 * discards); NULL if it can't */
struct sgx_pipe_shader *sgx_fs_for(struct sgx_context *ctx,
                                   struct sgx_pipe_shader *fs, bool lines);

/* a host-tiled core's: itself, or a variant reading the NPOT cubes it
 * samples as their atlases (lower_npot_cube_ht); NULL if it can't */
struct sgx_pipe_shader *sgx_fs_for_ht(struct sgx_context *ctx, struct sgx_pipe_shader *fs);

/* A USSE2 program as the draw needs it: made again when the values it was made
 * for have changed: the constant buffer dwords it reads (per-value immediates
 * stand in for the SA load the draws do not have yet).  false if it cannot be
 * made */
bool sgx_usse2_specialize(struct sgx_context *ctx, struct sgx_pipe_shader *so);
/* the same for a pixel program, made for the draw's shape (its texture words but the bases,
 * blend state and per-unit flags): so itself, or the variant of so for that shape; NULL if it
 * cannot be made */
struct sgx_pipe_shader *sgx_usse2_specialize_fs(struct sgx_context *ctx,
                                                struct sgx_pipe_shader *so);
/* an SGX544 pixel program's hoisted values (sgx_pipe_shader.hoist544) for the draw's uniform values,
 * into its secondary's values (prog.xsa544) */
void sgx_usse2_hoist_values(struct sgx_context *ctx, struct sgx_pipe_shader *so);

/* The SGX544 pixel program's blend epilogue for the bound blend state:
 * false when blending is off or ONE/ZERO with ADD (opaque pass, no
 * epilogue); true with *b filled when the epilogue is needed. An
 * unrepresentable factor or equation leaves *b with an invalid value for
 * the compiler to refuse. */
bool sgx544_blend_options(const struct sgx_context *ctx, struct sgx2_blend *b);

#endif
